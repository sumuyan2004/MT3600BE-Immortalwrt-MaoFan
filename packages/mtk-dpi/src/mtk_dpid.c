// SPDX-License-Identifier: Apache-2.0
/*
 * mtk-dpid: Lightweight nDPI 5.0 + NFQUEUE DPI Daemon for MediaTek PPE/WED
 *
 * Works with fw4 smart delayed flow offloading:
 *  - Inspects only the initial packets of each forwarded TCP/UDP connection
 *  - Encodes classification, category, HQoS class, and block verdict into ct mark:
 *      bits  0..11 (0x00000FFF): app_id (nDPI protocol ID 1..4095)
 *      bits 12..15 (0x0000F000): hqos_class (0=default, 1..12=MTK QDMA HQoS class)
 *      bits 16..19 (0x000F0000): category (1..10 unified DPI category)
 *      bit  28     (0x10000000): DPI_DONE (triggers immediate fw4 PPE+WED offload)
 *      bit  29     (0x20000000): DPI_BLOCK (blocks flow & prevents offload)
 *  - Reads PPE-MIB-synced /proc/net/nf_conntrack every 2s to compute exact
 *    hardware-accelerated per-app, per-category, and per-device traffic & rates.
 */

#define _GNU_SOURCE
#include <arpa/inet.h>
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <json-c/json.h>
#include <libnfnetlink/libnfnetlink.h>
#include <libnetfilter_queue/libnetfilter_queue.h>
#include <linux/netfilter.h>
#include <linux/netfilter/nfnetlink_queue.h>
#include <linux/netlink.h>
#include <ndpi_api.h>
#include <net/if.h>
#include <netinet/in.h>
#include <netinet/ip.h>
#include <netinet/ip6.h>
#include <netinet/tcp.h>
#include <netinet/udp.h>
#include <poll.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <syslog.h>
#include <time.h>
#include <uci.h>
#include <unistd.h>

/* ct mark bit layout */
#define DPI_APP_MASK        0x00000FFFU
#define DPI_HQOS_SHIFT      12
#define DPI_HQOS_MASK       0x0000F000U
#define DPI_CAT_SHIFT       16
#define DPI_CAT_MASK        0x000F0000U
#define DPI_DONE_BIT        0x10000000U
#define DPI_BLOCK_BIT       0x20000000U
#define DPI_ALL_BITS        0x300FFFFFU
#define DPI_PRESERVE_MASK   (~DPI_ALL_BITS)

#define MAX_APPS            4096
#define MAX_CATS            11 /* 1..10 */
#define FLOW_BUCKETS        4096
#define MAX_INSPECT_FLOWS   8192
#define CT_BUCKETS          4096
#define MAX_DEVS            256
#define MAX_DEV_APPS        64
#define MAX_EVENTS          64
#define MAX_FILTER_RULES    64
#define MAX_APP_HQOS_RULES  64
#define MAX_WHITELIST       64
#define MAX_HOSTS           512

#define PROTOS_FILE         "/etc/mtk_dpi/protos.txt"
#define CUSTOM_PROTOS_FILE  "/etc/mtk_dpi/custom_protos.txt"
#define STATS_JSON_PATH     "/var/run/mtk_dpi_stats.json"
#define STATS_JSON_TMP      "/var/run/mtk_dpi_stats.json.tmp"
#define CATALOG_JSON_PATH   "/var/run/mtk_dpi_catalog.json"
#define CATALOG_JSON_TMP    "/var/run/mtk_dpi_catalog.json.tmp"

/* Unified DPI categories */
enum {
	CAT_UNKNOWN  = 0,
	CAT_GAME     = 1,
	CAT_VOIP     = 2,
	CAT_VIDEO    = 3,
	CAT_CHAT     = 4,
	CAT_WEB      = 5,
	CAT_SHOPPING = 6,
	CAT_DOWNLOAD = 7,
	CAT_MUSIC    = 8,
	CAT_VPN      = 9,
	CAT_OTHER    = 10
};

static const char *const CAT_KEYS[MAX_CATS] = {
	"unknown", "game", "voip", "video", "chat",
	"web", "shopping", "download", "music", "vpn", "other"
};

static const char *const CAT_NAMES_ZH[MAX_CATS] = {
	"未分类", "游戏", "语音/会议", "视频/直播", "社交/聊天",
	"网页/办公", "购物/生活", "下载/网盘/P2P", "音乐", "代理/远程", "网络/其他"
};

typedef struct {
	const char *proto_name;
	const char *zh_name;
	uint8_t forced_cat; /* 0 = use nDPI category */
} zh_app_map_t;

static const zh_app_map_t ZH_APPS[] = {
	/* Gaming */
	{ "HonorOfKings",      "王者荣耀",          CAT_GAME },
	{ "PeacekeeperElite",  "和平精英",          CAT_GAME },
	{ "LeagueOfLegends",   "英雄联盟",          CAT_GAME },
	{ "MihoyoGames",       "米哈游(原神/星铁)",  CAT_GAME },
	{ "Valorant",          "无畏契约",          CAT_GAME },
	{ "TencentGames",      "腾讯游戏",          CAT_GAME },
	{ "NetEaseGames",      "网易游戏",          CAT_GAME },
	{ "Steam",             "Steam 游戏",        CAT_GAME },
	{ "EpicGames",         "Epic Games",        CAT_GAME },
	{ "Blizzard",          "暴雪战网",          CAT_GAME },
	{ "ConsoleGaming",     "主机游戏(PS/Xbox)", CAT_GAME },
	{ "Roblox",            "Roblox",            CAT_GAME },
	/* VoIP / Meetings */
	{ "TencentMeeting",    "腾讯会议",          CAT_VOIP },
	{ "Zoom",              "Zoom 会议",         CAT_VOIP },
	{ "STUN",              "STUN / P2P 通话",   CAT_VOIP },
	{ "RTP",               "RTP 实时音视频",    CAT_VOIP },
	{ "TelegramVoIP",      "Telegram 通话",     CAT_VOIP },
	/* Video & Live */
	{ "Bilibili",          "哔哩哔哩 (B站)",    CAT_VIDEO },
	{ "Douyin",            "抖音",              CAT_VIDEO },
	{ "TikTok",            "TikTok / 抖音国际", CAT_VIDEO },
	{ "Kuaishou",          "快手",              CAT_VIDEO },
	{ "iQIYI",             "爱奇艺",            CAT_VIDEO },
	{ "TencentVideo",      "腾讯视频",          CAT_VIDEO },
	{ "Youku",             "优酷视频",          CAT_VIDEO },
	{ "MangoTV",           "芒果TV",            CAT_VIDEO },
	{ "Huya",              "虎牙直播",          CAT_VIDEO },
	{ "Douyu",             "斗鱼直播",          CAT_VIDEO },
	{ "YouTube",           "YouTube",           CAT_VIDEO },
	{ "Netflix",           "Netflix",           CAT_VIDEO },
	{ "Twitch",            "Twitch 直播",       CAT_VIDEO },
	/* Chat & Social */
	{ "WeChat",            "微信",              CAT_CHAT },
	{ "QQ",                "QQ",                CAT_CHAT },
	{ "Xiaohongshu",       "小红书",            CAT_CHAT },
	{ "SinaWeibo",         "新浪微博",          CAT_CHAT },
	{ "Zhihu",             "知乎",              CAT_CHAT },
	{ "BaiduTieba",        "百度贴吧",          CAT_CHAT },
	{ "DingTalk",          "钉钉",              CAT_CHAT },
	{ "Feishu",            "飞书",              CAT_CHAT },
	{ "WeCom",             "企业微信",          CAT_CHAT },
	{ "Telegram",          "Telegram",          CAT_CHAT },
	{ "Discord",           "Discord",           CAT_CHAT },
	/* Bulk Download / Netdisk / P2P */
	{ "SteamDownload",     "Steam 游戏下载",    CAT_DOWNLOAD },
	{ "BitTorrent",        "BitTorrent / PT",   CAT_DOWNLOAD },
	{ "Xunlei",            "迅雷下载",          CAT_DOWNLOAD },
	{ "BaiduPan",          "百度网盘",          CAT_DOWNLOAD },
	{ "AliyunPan",         "阿里云盘",          CAT_DOWNLOAD },
	{ "QuarkPan",          "夸克网盘",          CAT_DOWNLOAD },
	{ "Pan115",            "115 网盘",          CAT_DOWNLOAD },
	{ "WindowsUpdate",     "Windows 更新",      CAT_DOWNLOAD },
	{ "AppleStore",        "Apple 应用/更新",   CAT_DOWNLOAD },
	{ "Speedtest",         "网络测速",          CAT_DOWNLOAD },
	/* Music */
	{ "NetEaseMusic",      "网易云音乐",        CAT_MUSIC },
	{ "QQMusic",           "QQ 音乐",           CAT_MUSIC },
	{ "KugouMusic",        "酷狗/酷我音乐",     CAT_MUSIC },
	{ "Spotify",           "Spotify",           CAT_MUSIC },
	/* Shopping */
	{ "Taobao",            "淘宝/天猫",         CAT_SHOPPING },
	{ "JD",                "京东",              CAT_SHOPPING },
	{ "Pinduoduo",         "拼多多",            CAT_SHOPPING },
	{ "Meituan",           "美团/大众点评",     CAT_SHOPPING },
	{ "Ctrip",             "携程旅行",          CAT_SHOPPING },
	/* AI & Web */
	{ "OpenAI",            "ChatGPT / OpenAI",  CAT_WEB },
	{ "Anthropic",         "Claude AI",         CAT_WEB },
	{ "DeepSeek",          "DeepSeek",          CAT_WEB },
	{ "GeminiAI",          "Google Gemini",     CAT_WEB },
	{ "GitHub",            "GitHub",            CAT_WEB },
	{ "TLS",               "HTTPS (通用加密)",  CAT_WEB },
	{ "QUIC",              "QUIC (HTTP/3)",     CAT_WEB },
	{ "HTTP",              "HTTP 网页",         CAT_WEB },
	{ "HTTP2",             "HTTP/2 网页",       CAT_WEB },
	/* VPN & Remote */
	{ "WireGuard",         "WireGuard VPN",     CAT_VPN },
	{ "OpenVPN",           "OpenVPN",           CAT_VPN },
	{ "SSH",               "SSH 远程终端",      CAT_VPN },
	{ "RDP",               "RDP 远程桌面",      CAT_VPN },
	/* Network / Other */
	{ "DNS",               "DNS 域名解析",      CAT_OTHER },
	{ "NTP",               "NTP 时间同步",      CAT_OTHER },
	{ NULL, NULL, 0 }
};

/* ---------------- Configuration structures ---------------- */

typedef struct {
	int enabled;
	char name[64];
	int target_type;      /* 0=all, 1=ip, 2=mac */
	char target[256];     /* comma-separated IPs or MACs */
	int match_type;       /* 0=app, 1=category */
	uint16_t app_ids[64];
	int app_count;
	uint32_t cat_mask;    /* bit (1 << cat_id) */
	uint8_t weekday_mask; /* bit (1 << wday), 0=Sun..6=Sat */
	int start_min;        /* 0..1439, -1 if unset */
	int end_min;          /* 0..1439, -1 if unset */
	int action;           /* 1=block */
} filter_rule_t;

typedef struct {
	int enabled;
	uint16_t proto_id;
	char app_name[48];
	uint8_t class_id;
} app_hqos_rule_t;

typedef struct {
	int enabled;
	int delay_packets;
	int max_inspect_packets;
	int queue_num;
	int hqos_enable;
	int stats_enable;
	char lan_ifname[32];
	uint8_t cat_hqos[MAX_CATS];
	app_hqos_rule_t app_hqos[MAX_APP_HQOS_RULES];
	int app_hqos_count;
	filter_rule_t filters[MAX_FILTER_RULES];
	int filter_count;
	char whitelist[MAX_WHITELIST][64];
	int whitelist_count;
} dpi_config_t;

/* ---------------- Flow inspection cache ---------------- */

typedef struct {
	uint8_t family; /* AF_INET or AF_INET6 */
	uint8_t proto;  /* IPPROTO_TCP or IPPROTO_UDP */
	uint16_t port_a;
	uint16_t port_b;
	uint8_t addr_a[16];
	uint8_t addr_b[16];
} flow_key_t;

typedef struct flow_entry {
	flow_key_t key;
	struct ndpi_flow_struct *ndpi_flow;
	uint64_t last_seen_ms;
	uint16_t pkts;
	uint8_t orig_is_a;
	uint8_t has_mac;
	uint8_t client_mac[6];
	uint8_t client_family;
	uint8_t client_ip[16];
	struct flow_entry *next;
} flow_entry_t;

/* ---------------- Stats structures ---------------- */

typedef struct {
	uint64_t rx_bytes_total;
	uint64_t tx_bytes_total;
	uint64_t rx_bps;
	uint64_t tx_bps;
	uint64_t rx_window;
	uint64_t tx_window;
	uint32_t active_flows;
	uint32_t offloaded_flows;
	uint64_t blocked_hits;
	uint8_t last_cat;
	uint8_t last_hqos;
} app_stat_t;

typedef struct {
	uint64_t rx_bytes_total;
	uint64_t tx_bytes_total;
	uint64_t rx_bps;
	uint64_t tx_bps;
	uint64_t rx_window;
	uint64_t tx_window;
	uint32_t active_flows;
} cat_stat_t;

typedef struct {
	uint16_t app_id;
	uint8_t cat_id;
	uint64_t rx_bytes;
	uint64_t tx_bytes;
	uint64_t rx_bps;
	uint64_t tx_bps;
	uint64_t rx_window;
	uint64_t tx_window;
} dev_app_stat_t;

typedef struct {
	char ip[INET6_ADDRSTRLEN];
	char mac[20];
	char hostname[64];
	uint64_t rx_bytes_total;
	uint64_t tx_bytes_total;
	uint64_t rx_bps;
	uint64_t tx_bps;
	uint64_t rx_window;
	uint64_t tx_window;
	uint32_t active_flows;
	uint64_t blocked_hits;
	dev_app_stat_t apps[MAX_DEV_APPS];
	int app_count;
} dev_stat_t;

typedef struct {
	time_t ts;
	char client_ip[INET6_ADDRSTRLEN];
	char client_mac[20];
	char hostname[64];
	uint16_t app_id;
	uint8_t cat_id;
	uint8_t hqos_class;
	uint8_t blocked;
	char sni[80];
} dpi_event_t;

typedef struct ct_entry {
	uint32_t hash;
	char key[128];
	uint64_t prev_tx;
	uint64_t prev_rx;
	uint32_t gen;
	struct ct_entry *next;
} ct_entry_t;

typedef struct {
	char ip[INET6_ADDRSTRLEN];
	char mac[20];
	char hostname[64];
} host_entry_t;

/* ---------------- Globals ---------------- */

static volatile sig_atomic_t g_running = 1;
static volatile sig_atomic_t g_reload_cfg = 0;
static volatile sig_atomic_t g_reset_stats = 0;

static struct ndpi_detection_module_struct *g_ndpi = NULL;
static uint32_t g_ndpi_flow_size = 0;
static dpi_config_t g_cfg;

static flow_entry_t *g_flow_ht[FLOW_BUCKETS];
static int g_flow_count = 0;

static ct_entry_t *g_ct_ht[CT_BUCKETS];
static uint32_t g_ct_gen = 0;

static app_stat_t g_app_stats[MAX_APPS];
static cat_stat_t g_cat_stats[MAX_CATS];
static dev_stat_t g_dev_stats[MAX_DEVS];
static int g_dev_count = 0;

static dpi_event_t g_events[MAX_EVENTS];
static int g_event_head = 0;
static int g_event_count = 0;

static host_entry_t g_hosts[MAX_HOSTS];
static int g_host_count = 0;

static uint32_t g_lan_ip_be = 0;
static uint32_t g_lan_mask_be = 0;

static uint64_t g_total_pkts_inspected = 0;
static uint64_t g_total_flows_classified = 0;
static uint64_t g_total_blocked_hits = 0;
static uint32_t g_active_dpi_flows = 0;
static uint32_t g_offloaded_dpi_flows = 0;
static int g_stats_yday = -1;
static time_t g_start_time = 0;
static uint64_t g_last_tick_ms = 0;

/* ---------------- Utility helpers ---------------- */

static uint64_t now_mono_ms(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (uint64_t)ts.tv_sec * 1000ULL + (uint64_t)(ts.tv_nsec / 1000000ULL);
}

static uint32_t fnv1a_bytes(const void *data, size_t len)
{
	const uint8_t *p = (const uint8_t *)data;
	uint32_t h = 2166136261U;
	for (size_t i = 0; i < len; i++) {
		h ^= p[i];
		h *= 16777619U;
	}
	return h;
}

static void mac_to_str(const uint8_t mac[6], char out[20])
{
	snprintf(out, 20, "%02x:%02x:%02x:%02x:%02x:%02x",
		 mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
}

static void str_trim_inplace(char *s)
{
	if (!s) return;
	char *p = s;
	while (*p && isspace((unsigned char)*p)) p++;
	if (p != s) memmove(s, p, strlen(p) + 1);
	size_t n = strlen(s);
	while (n > 0 && isspace((unsigned char)s[n - 1])) s[--n] = '\0';
}

static int parse_hhmm(const char *s)
{
	int h = 0, m = 0;
	if (!s || !*s) return -1;
	if (sscanf(s, "%d:%d", &h, &m) != 2) return -1;
	if (h < 0 || h > 23 || m < 0 || m > 59) return -1;
	return h * 60 + m;
}

static uint8_t cat_key_to_id(const char *key)
{
	if (!key || !*key) return CAT_UNKNOWN;
	for (int i = 1; i < MAX_CATS; i++) {
		if (strcasecmp(key, CAT_KEYS[i]) == 0)
			return (uint8_t)i;
	}
	return CAT_UNKNOWN;
}

static const char *get_proto_raw_name(uint16_t app_id)
{
	if (app_id == 0 || !g_ndpi) return "Unknown";
	const char *n = ndpi_get_proto_name(g_ndpi, app_id);
	return (n && *n) ? n : "Unknown";
}

static const zh_app_map_t *find_zh_map(const char *proto_name)
{
	if (!proto_name || !*proto_name) return NULL;
	for (int i = 0; ZH_APPS[i].proto_name != NULL; i++) {
		if (strcasecmp(ZH_APPS[i].proto_name, proto_name) == 0)
			return &ZH_APPS[i];
	}
	return NULL;
}

static const char *get_proto_display_name(uint16_t app_id)
{
	if (app_id == 0) return "未识别流量";
	const char *raw = get_proto_raw_name(app_id);
	const zh_app_map_t *zm = find_zh_map(raw);
	return zm ? zm->zh_name : raw;
}

static uint8_t map_ndpi_category(uint16_t app_id, ndpi_protocol_category_t cat)
{
	const char *raw = get_proto_raw_name(app_id);
	const zh_app_map_t *zm = find_zh_map(raw);
	if (zm && zm->forced_cat != 0)
		return zm->forced_cat;

	switch (cat) {
	case NDPI_PROTOCOL_CATEGORY_GAME:
		return CAT_GAME;
	case NDPI_PROTOCOL_CATEGORY_VOIP:
		return CAT_VOIP;
	case NDPI_PROTOCOL_CATEGORY_VIDEO:
	case NDPI_PROTOCOL_CATEGORY_STREAMING:
	case NDPI_PROTOCOL_CATEGORY_MEDIA:
		return CAT_VIDEO;
	case NDPI_PROTOCOL_CATEGORY_CHAT:
	case NDPI_PROTOCOL_CATEGORY_SOCIAL_NETWORK:
		return CAT_CHAT;
	case NDPI_PROTOCOL_CATEGORY_WEB:
	case NDPI_PROTOCOL_CATEGORY_MAIL:
	case NDPI_PROTOCOL_CATEGORY_COLLABORATIVE:
	case NDPI_PROTOCOL_CATEGORY_CLOUD:
	case NDPI_PROTOCOL_CATEGORY_PRODUCTIVITY:
	case NDPI_PROTOCOL_CATEGORY_ARTIFICIAL_INTELLIGENCE:
	case NDPI_PROTOCOL_CATEGORY_NEWS:
	case NDPI_PROTOCOL_CATEGORY_BLOG_FORUM:
	case NDPI_PROTOCOL_CATEGORY_EDU_CATION:
	case NDPI_PROTOCOL_CATEGORY_FINANCE:
		return CAT_WEB;
	case NDPI_PROTOCOL_CATEGORY_SHOPPING:
	case NDPI_PROTOCOL_CATEGORY_FOOD:
	case NDPI_PROTOCOL_CATEGORY_TRAVEL:
		return CAT_SHOPPING;
	case NDPI_PROTOCOL_CATEGORY_DOWNLOAD_FT:
	case NDPI_PROTOCOL_CATEGORY_FILE_SHARING:
	case NDPI_PROTOCOL_CATEGORY_SW_UPDATE:
	case NDPI_PROTOCOL_CATEGORY_DATA_TRANSFER:
		return CAT_DOWNLOAD;
	case NDPI_PROTOCOL_CATEGORY_MUSIC:
		return CAT_MUSIC;
	case NDPI_PROTOCOL_CATEGORY_VPN:
	case NDPI_PROTOCOL_CATEGORY_REMOTE_ACCESS:
		return CAT_VPN;
	default:
		return CAT_OTHER;
	}
}

/* ---------------- LAN & Host Cache ---------------- */

static void refresh_lan_subnet(void)
{
	int fd = socket(AF_INET, SOCK_DGRAM, 0);
	if (fd < 0) return;

	struct ifreq ifr;
	memset(&ifr, 0, sizeof(ifr));
	snprintf(ifr.ifr_name, sizeof(ifr.ifr_name), "%s",
		 g_cfg.lan_ifname[0] ? g_cfg.lan_ifname : "br-lan");

	if (ioctl(fd, SIOCGIFADDR, &ifr) == 0) {
		g_lan_ip_be = ((struct sockaddr_in *)&ifr.ifr_addr)->sin_addr.s_addr;
	}
	if (ioctl(fd, SIOCGIFNETMASK, &ifr) == 0) {
		g_lan_mask_be = ((struct sockaddr_in *)&ifr.ifr_netmask)->sin_addr.s_addr;
	}
	close(fd);
}

static void add_or_update_host(const char *ip, const char *mac, const char *hostname)
{
	if (!ip || !*ip) return;
	for (int i = 0; i < g_host_count; i++) {
		if (strcmp(g_hosts[i].ip, ip) == 0) {
			if (mac && *mac) snprintf(g_hosts[i].mac, sizeof(g_hosts[i].mac), "%s", mac);
			if (hostname && *hostname && strcmp(hostname, "*") != 0)
				snprintf(g_hosts[i].hostname, sizeof(g_hosts[i].hostname), "%s", hostname);
			return;
		}
	}
	if (g_host_count >= MAX_HOSTS) return;
	host_entry_t *h = &g_hosts[g_host_count++];
	memset(h, 0, sizeof(*h));
	snprintf(h->ip, sizeof(h->ip), "%s", ip);
	if (mac && *mac) {
		for (size_t i = 0; mac[i] && i + 1 < sizeof(h->mac); i++)
			h->mac[i] = (char)tolower((unsigned char)mac[i]);
	}
	if (hostname && *hostname && strcmp(hostname, "*") != 0)
		snprintf(h->hostname, sizeof(h->hostname), "%s", hostname);
}

static void refresh_host_cache(void)
{
	g_host_count = 0;

	/* 1. /tmp/dhcp.leases: <exp> <mac> <ip> <hostname> <clid> */
	FILE *fp = fopen("/tmp/dhcp.leases", "r");
	if (fp) {
		char line[256];
		while (fgets(line, sizeof(line), fp)) {
			char mac[32] = "", ip[64] = "", host[64] = "";
			if (sscanf(line, "%*s %31s %63s %63s", mac, ip, host) >= 2)
				add_or_update_host(ip, mac, host);
		}
		fclose(fp);
	}

	/* 2. /proc/net/arp */
	fp = fopen("/proc/net/arp", "r");
	if (fp) {
		char line[256];
		if (fgets(line, sizeof(line), fp)) { /* skip header */
			while (fgets(line, sizeof(line), fp)) {
				char ip[64] = "", mac[32] = "", dev[32] = "";
				if (sscanf(line, "%63s %*s %*s %31s %*s %31s", ip, mac, dev) == 3) {
					if (strcmp(mac, "00:00:00:00:00:00") != 0 &&
					    strcmp(dev, g_cfg.lan_ifname[0] ? g_cfg.lan_ifname : "br-lan") == 0) {
						add_or_update_host(ip, mac, "");
					}
				}
			}
		}
		fclose(fp);
	}
}

static const host_entry_t *lookup_host_by_ip(const char *ip)
{
	if (!ip || !*ip) return NULL;
	for (int i = 0; i < g_host_count; i++) {
		if (strcmp(g_hosts[i].ip, ip) == 0)
			return &g_hosts[i];
	}
	return NULL;
}

static const host_entry_t *lookup_host_by_mac(const char *mac)
{
	if (!mac || !*mac) return NULL;
	for (int i = 0; i < g_host_count; i++) {
		if (g_hosts[i].mac[0] && strcasecmp(g_hosts[i].mac, mac) == 0)
			return &g_hosts[i];
	}
	return NULL;
}

static bool is_lan_ipv4_be(uint32_t ip_be)
{
	if (g_lan_ip_be != 0 && g_lan_mask_be != 0) {
		if (ip_be == g_lan_ip_be) return false;
		return (ip_be & g_lan_mask_be) == (g_lan_ip_be & g_lan_mask_be);
	}
	uint32_t ip = ntohl(ip_be);
	if ((ip & 0xFF000000U) == 0x0A000000U) return true;
	if ((ip & 0xFFF00000U) == 0xAC100000U) return true;
	if ((ip & 0xFFFF0000U) == 0xC0A80000U) return true;
	return false;
}

static bool is_lan_ip_str(const char *ip)
{
	struct in_addr v4;
	if (inet_pton(AF_INET, ip, &v4) == 1)
		return is_lan_ipv4_be(v4.s_addr);

	struct in6_addr v6;
	if (inet_pton(AF_INET6, ip, &v6) == 1) {
		if ((v6.s6_addr[0] & 0xFE) == 0xFC) return true; /* ULA */
		if (lookup_host_by_ip(ip) != NULL) return true;
	}
	return false;
}

/* ---------------- UCI Config & nDPI Initialization ---------------- */

static uint16_t resolve_proto_name(const char *name)
{
	if (!name || !*name || !g_ndpi) return 0;
	if (isdigit((unsigned char)name[0])) {
		long v = strtol(name, NULL, 10);
		if (v > 0 && v < MAX_APPS) return (uint16_t)v;
	}
	uint16_t id = ndpi_get_proto_by_name(g_ndpi, name);
	return (id < MAX_APPS) ? id : 0;
}

static void write_catalog_json(void)
{
	if (!g_ndpi) return;

	struct json_object *root = json_object_new_object();
	struct json_object *cats = json_object_new_array();
	for (int i = 1; i < MAX_CATS; i++) {
		struct json_object *c = json_object_new_object();
		json_object_object_add(c, "id", json_object_new_int(i));
		json_object_object_add(c, "key", json_object_new_string(CAT_KEYS[i]));
		json_object_object_add(c, "name", json_object_new_string(CAT_NAMES_ZH[i]));
		json_object_array_add(cats, c);
	}
	json_object_object_add(root, "categories", cats);

	struct json_object *apps = json_object_new_array();
	uint32_t num_protos = ndpi_get_num_protocols(g_ndpi);
	if (num_protos > MAX_APPS) num_protos = MAX_APPS;

	/* First emit curated ZH_APPS + custom protocols (ID >= 468) */
	bool emitted[MAX_APPS];
	memset(emitted, 0, sizeof(emitted));

	for (int i = 0; ZH_APPS[i].proto_name != NULL; i++) {
		uint16_t pid = ndpi_get_proto_by_name(g_ndpi, ZH_APPS[i].proto_name);
		if (pid == 0 || pid >= num_protos || emitted[pid]) continue;
		emitted[pid] = true;
		ndpi_protocol dummy;
		memset(&dummy, 0, sizeof(dummy));
		dummy.proto.app_protocol = pid;
		uint8_t cid = map_ndpi_category(pid, ndpi_get_proto_category(g_ndpi, dummy));

		struct json_object *a = json_object_new_object();
		json_object_object_add(a, "id", json_object_new_int(pid));
		json_object_object_add(a, "proto", json_object_new_string(ZH_APPS[i].proto_name));
		json_object_object_add(a, "name", json_object_new_string(ZH_APPS[i].zh_name));
		json_object_object_add(a, "cat_id", json_object_new_int(cid));
		json_object_object_add(a, "cat_key", json_object_new_string(CAT_KEYS[cid]));
		json_object_object_add(a, "cat_name", json_object_new_string(CAT_NAMES_ZH[cid]));
		json_object_array_add(apps, a);
	}

	/* Emit any additional user custom protocols loaded from custom_protos.txt */
	for (uint32_t pid = 1; pid < num_protos; pid++) {
		if (emitted[pid]) continue;
		if (!ndpi_is_custom_protocol(g_ndpi, (uint16_t)pid)) continue;
		const char *raw = ndpi_get_proto_name(g_ndpi, (uint16_t)pid);
		if (!raw || !*raw) continue;
		emitted[pid] = true;
		ndpi_protocol dummy;
		memset(&dummy, 0, sizeof(dummy));
		dummy.proto.app_protocol = (uint16_t)pid;
		uint8_t cid = map_ndpi_category((uint16_t)pid, ndpi_get_proto_category(g_ndpi, dummy));

		struct json_object *a = json_object_new_object();
		json_object_object_add(a, "id", json_object_new_int((int)pid));
		json_object_object_add(a, "proto", json_object_new_string(raw));
		json_object_object_add(a, "name", json_object_new_string(raw));
		json_object_object_add(a, "cat_id", json_object_new_int(cid));
		json_object_object_add(a, "cat_key", json_object_new_string(CAT_KEYS[cid]));
		json_object_object_add(a, "cat_name", json_object_new_string(CAT_NAMES_ZH[cid]));
		json_object_array_add(apps, a);
	}

	json_object_object_add(root, "apps", apps);
	json_object_object_add(root, "total_ndpi_protocols", json_object_new_int((int)num_protos));

	const char *js = json_object_to_json_string_ext(root, JSON_C_TO_STRING_PLAIN);
	FILE *fp = fopen(CATALOG_JSON_TMP, "w");
	if (fp) {
		fputs(js, fp);
		fputc('\n', fp);
		fclose(fp);
		rename(CATALOG_JSON_TMP, CATALOG_JSON_PATH);
	}
	json_object_put(root);
}

static int init_ndpi_engine(void)
{
	if (g_ndpi) {
		ndpi_exit_detection_module(g_ndpi);
		g_ndpi = NULL;
	}

	g_ndpi = ndpi_init_detection_module(NULL);
	if (!g_ndpi) {
		syslog(LOG_ERR, "ndpi_init_detection_module() failed");
		return -1;
	}

	if (access(PROTOS_FILE, R_OK) == 0) {
		if (ndpi_load_protocols_file(g_ndpi, PROTOS_FILE) != 0)
			syslog(LOG_WARNING, "Warning loading %s", PROTOS_FILE);
	}
	if (access(CUSTOM_PROTOS_FILE, R_OK) == 0) {
		if (ndpi_load_protocols_file(g_ndpi, CUSTOM_PROTOS_FILE) != 0)
			syslog(LOG_WARNING, "Warning loading %s", CUSTOM_PROTOS_FILE);
	}

	if (ndpi_finalize_initialization(g_ndpi) != 0) {
		syslog(LOG_ERR, "ndpi_finalize_initialization() failed");
		ndpi_exit_detection_module(g_ndpi);
		g_ndpi = NULL;
		return -1;
	}

	g_ndpi_flow_size = ndpi_detection_get_sizeof_ndpi_flow_struct();
	syslog(LOG_INFO, "nDPI 5.0 engine ready (%u protocols, flow_size=%u)",
	       ndpi_get_num_protocols(g_ndpi), g_ndpi_flow_size);
	return 0;
}

static void load_uci_config(int cli_qnum, int cli_max_inspect)
{
	memset(&g_cfg, 0, sizeof(g_cfg));
	g_cfg.enabled = 1;
	g_cfg.delay_packets = 25;
	g_cfg.max_inspect_packets = (cli_max_inspect > 0) ? cli_max_inspect : 20;
	g_cfg.queue_num = (cli_qnum >= 0) ? cli_qnum : 100;
	g_cfg.hqos_enable = 1;
	g_cfg.stats_enable = 1;
	snprintf(g_cfg.lan_ifname, sizeof(g_cfg.lan_ifname), "br-lan");

	/* Sensible defaults before reading UCI */
	g_cfg.cat_hqos[CAT_GAME]     = 1;
	g_cfg.cat_hqos[CAT_VOIP]     = 1;
	g_cfg.cat_hqos[CAT_VIDEO]    = 2;
	g_cfg.cat_hqos[CAT_MUSIC]    = 2;
	g_cfg.cat_hqos[CAT_VPN]      = 2;
	g_cfg.cat_hqos[CAT_CHAT]     = 3;
	g_cfg.cat_hqos[CAT_WEB]      = 3;
	g_cfg.cat_hqos[CAT_SHOPPING] = 3;
	g_cfg.cat_hqos[CAT_DOWNLOAD] = 4;
	g_cfg.cat_hqos[CAT_OTHER]    = 0;

	struct uci_context *ctx = uci_alloc_context();
	if (!ctx) return;

	struct uci_package *pkg = NULL;
	if (uci_load(ctx, "mtk_dpi", &pkg) != UCI_OK || !pkg) {
		uci_free_context(ctx);
		return;
	}

	struct uci_element *e;
	uci_foreach_element(&pkg->sections, e) {
		struct uci_section *s = uci_to_section(e);
		if (!s || !s->type) continue;

		if (strcmp(s->type, "dpi") == 0) {
			const char *v;
			if ((v = uci_lookup_option_string(ctx, s, "enabled")))
				g_cfg.enabled = atoi(v);
			if ((v = uci_lookup_option_string(ctx, s, "delay_packets")))
				g_cfg.delay_packets = atoi(v);
			if ((v = uci_lookup_option_string(ctx, s, "max_inspect_packets")))
				g_cfg.max_inspect_packets = atoi(v);
			if ((v = uci_lookup_option_string(ctx, s, "hqos_enable")))
				g_cfg.hqos_enable = atoi(v);
			if ((v = uci_lookup_option_string(ctx, s, "stats_enable")))
				g_cfg.stats_enable = atoi(v);
			if ((v = uci_lookup_option_string(ctx, s, "lan_ifname")) && *v)
				snprintf(g_cfg.lan_ifname, sizeof(g_cfg.lan_ifname), "%s", v);

			struct uci_option *wl = uci_lookup_option(ctx, s, "whitelist");
			if (wl && wl->type == UCI_TYPE_LIST) {
				struct uci_element *le;
				uci_foreach_element(&wl->v.list, le) {
					if (g_cfg.whitelist_count >= MAX_WHITELIST) break;
					if (le->name && *le->name) {
						snprintf(g_cfg.whitelist[g_cfg.whitelist_count],
							 sizeof(g_cfg.whitelist[0]), "%s", le->name);
						str_trim_inplace(g_cfg.whitelist[g_cfg.whitelist_count]);
						g_cfg.whitelist_count++;
					}
				}
			}
		} else if (strcmp(s->type, "cat_hqos") == 0) {
			const char *cat = uci_lookup_option_string(ctx, s, "category");
			const char *cls = uci_lookup_option_string(ctx, s, "class_id");
			uint8_t cid = cat_key_to_id(cat);
			if (cid >= 1 && cid < MAX_CATS && cls) {
				int c = atoi(cls);
				if (c >= 0 && c <= 12)
					g_cfg.cat_hqos[cid] = (uint8_t)c;
			}
		} else if (strcmp(s->type, "app_hqos") == 0) {
			if (g_cfg.app_hqos_count >= MAX_APP_HQOS_RULES) continue;
			const char *en = uci_lookup_option_string(ctx, s, "enabled");
			const char *app = uci_lookup_option_string(ctx, s, "app");
			const char *cls = uci_lookup_option_string(ctx, s, "class_id");
			if (en && atoi(en) == 0) continue;
			if (!app || !*app || !cls) continue;
			int c = atoi(cls);
			uint16_t pid = resolve_proto_name(app);
			if (pid > 0 && c >= 0 && c <= 12) {
				app_hqos_rule_t *r = &g_cfg.app_hqos[g_cfg.app_hqos_count++];
				r->enabled = 1;
				r->proto_id = pid;
				r->class_id = (uint8_t)c;
				snprintf(r->app_name, sizeof(r->app_name), "%s", app);
			}
		} else if (strcmp(s->type, "filter_rule") == 0) {
			if (g_cfg.filter_count >= MAX_FILTER_RULES) continue;
			const char *en = uci_lookup_option_string(ctx, s, "enabled");
			if (en && atoi(en) == 0) continue;

			filter_rule_t *r = &g_cfg.filters[g_cfg.filter_count];
			memset(r, 0, sizeof(*r));
			r->enabled = 1;
			r->start_min = -1;
			r->end_min = -1;
			r->action = 1;

			const char *v;
			if ((v = uci_lookup_option_string(ctx, s, "name")))
				snprintf(r->name, sizeof(r->name), "%s", v);

			v = uci_lookup_option_string(ctx, s, "target_type");
			if (v && strcasecmp(v, "ip") == 0) r->target_type = 1;
			else if (v && strcasecmp(v, "mac") == 0) r->target_type = 2;
			else r->target_type = 0;

			if ((v = uci_lookup_option_string(ctx, s, "target")))
				snprintf(r->target, sizeof(r->target), "%s", v);

			v = uci_lookup_option_string(ctx, s, "match_type");
			r->match_type = (v && strcasecmp(v, "category") == 0) ? 1 : 0;

			if ((v = uci_lookup_option_string(ctx, s, "apps")) && *v) {
				char buf[512];
				snprintf(buf, sizeof(buf), "%s", v);
				char *save = NULL, *tok = strtok_r(buf, ",; ", &save);
				while (tok && r->app_count < 64) {
					uint16_t pid = resolve_proto_name(tok);
					if (pid > 0) r->app_ids[r->app_count++] = pid;
					tok = strtok_r(NULL, ",; ", &save);
				}
			}

			if ((v = uci_lookup_option_string(ctx, s, "categories")) && *v) {
				char buf[256];
				snprintf(buf, sizeof(buf), "%s", v);
				char *save = NULL, *tok = strtok_r(buf, ",; ", &save);
				while (tok) {
					uint8_t cid = cat_key_to_id(tok);
					if (cid >= 1 && cid < MAX_CATS)
						r->cat_mask |= (1U << cid);
					tok = strtok_r(NULL, ",; ", &save);
				}
			}

			if ((v = uci_lookup_option_string(ctx, s, "weekdays")) && *v) {
				char buf[64];
				snprintf(buf, sizeof(buf), "%s", v);
				char *save = NULL, *tok = strtok_r(buf, ",; ", &save);
				while (tok) {
					int wd = atoi(tok);
					if (wd >= 0 && wd <= 6)
						r->weekday_mask |= (uint8_t)(1U << wd);
					tok = strtok_r(NULL, ",; ", &save);
				}
			} else {
				r->weekday_mask = 0x7F; /* all 7 days */
			}

			if ((v = uci_lookup_option_string(ctx, s, "start_time")))
				r->start_min = parse_hhmm(v);
			if ((v = uci_lookup_option_string(ctx, s, "end_time")))
				r->end_min = parse_hhmm(v);

			if ((r->match_type == 0 && r->app_count > 0) ||
			    (r->match_type == 1 && r->cat_mask != 0)) {
				g_cfg.filter_count++;
			}
		}
	}

	if (g_cfg.max_inspect_packets < 5) g_cfg.max_inspect_packets = 5;
	if (g_cfg.max_inspect_packets > 100) g_cfg.max_inspect_packets = 100;

	uci_unload(ctx, pkg);
	uci_free_context(ctx);
}

/* ---------------- Policy Evaluation & Eviction ---------------- */

static bool token_list_matches(const char *list_str, const char *needle)
{
	if (!list_str || !*list_str || !needle || !*needle) return false;
	char buf[256];
	snprintf(buf, sizeof(buf), "%s", list_str);
	char *save = NULL, *tok = strtok_r(buf, ",; ", &save);
	while (tok) {
		if (strcasecmp(tok, needle) == 0)
			return true;
		tok = strtok_r(NULL, ",; ", &save);
	}
	return false;
}

static bool is_whitelisted(const char *client_ip, const char *client_mac)
{
	for (int i = 0; i < g_cfg.whitelist_count; i++) {
		if (client_ip && *client_ip && strcasecmp(g_cfg.whitelist[i], client_ip) == 0)
			return true;
		if (client_mac && *client_mac && strcasecmp(g_cfg.whitelist[i], client_mac) == 0)
			return true;
	}
	return false;
}

static bool rule_schedule_active(const filter_rule_t *r, const struct tm *lt)
{
	if (!(r->weekday_mask & (uint8_t)(1U << lt->tm_wday)))
		return false;

	if (r->start_min < 0 || r->end_min < 0)
		return true;

	int now_min = lt->tm_hour * 60 + lt->tm_min;
	if (r->start_min <= r->end_min) {
		return (now_min >= r->start_min && now_min <= r->end_min);
	} else {
		/* Overnight window, e.g., 22:00 - 07:00 */
		return (now_min >= r->start_min || now_min <= r->end_min);
	}
}

static bool should_block_flow(uint16_t app_id, uint8_t cat_id,
			      const char *client_ip, const char *client_mac)
{
	if (g_cfg.filter_count == 0) return false;
	if (is_whitelisted(client_ip, client_mac)) return false;

	time_t now = time(NULL);
	struct tm lt;
	localtime_r(&now, &lt);

	for (int i = 0; i < g_cfg.filter_count; i++) {
		const filter_rule_t *r = &g_cfg.filters[i];
		if (!r->enabled) continue;
		if (!rule_schedule_active(r, &lt)) continue;

		/* Match target device */
		if (r->target_type == 1) {
			if (!token_list_matches(r->target, client_ip)) continue;
		} else if (r->target_type == 2) {
			if (!token_list_matches(r->target, client_mac)) continue;
		}

		/* Match app or category */
		if (r->match_type == 1) {
			if (cat_id >= 1 && cat_id < MAX_CATS && (r->cat_mask & (1U << cat_id)))
				return true;
		} else {
			for (int j = 0; j < r->app_count; j++) {
				if (r->app_ids[j] == app_id)
					return true;
			}
		}
	}
	return false;
}

static uint8_t resolve_hqos_class(uint16_t app_id, uint8_t cat_id)
{
	if (!g_cfg.hqos_enable) return 0;

	for (int i = 0; i < g_cfg.app_hqos_count; i++) {
		if (g_cfg.app_hqos[i].enabled && g_cfg.app_hqos[i].proto_id == app_id)
			return g_cfg.app_hqos[i].class_id;
	}
	if (cat_id >= 1 && cat_id < MAX_CATS)
		return g_cfg.cat_hqos[cat_id];
	return 0;
}

static void run_conntrack_delete_mark(uint32_t val, uint32_t mask)
{
	char arg[64];
	snprintf(arg, sizeof(arg), "0x%x/0x%x", val, mask);
	pid_t pid = fork();
	if (pid == 0) {
		int fd = open("/dev/null", O_WRONLY);
		if (fd >= 0) {
			dup2(fd, STDOUT_FILENO);
			dup2(fd, STDERR_FILENO);
			close(fd);
		}
		execlp("conntrack", "conntrack", "-D", "-m", arg, (char *)NULL);
		_exit(127);
	} else if (pid > 0) {
		int status;
		waitpid(pid, &status, 0);
	}
}

static void evict_existing_blocked_flows(void)
{
	time_t now = time(NULL);
	struct tm lt;
	localtime_r(&now, &lt);

	for (int i = 0; i < g_cfg.filter_count; i++) {
		const filter_rule_t *r = &g_cfg.filters[i];
		if (!r->enabled || !rule_schedule_active(r, &lt)) continue;

		if (r->match_type == 1) {
			for (int c = 1; c < MAX_CATS; c++) {
				if (r->cat_mask & (1U << c)) {
					run_conntrack_delete_mark(
						DPI_DONE_BIT | ((uint32_t)c << DPI_CAT_SHIFT),
						DPI_DONE_BIT | DPI_CAT_MASK);
				}
			}
		} else {
			for (int j = 0; j < r->app_count; j++) {
				run_conntrack_delete_mark(
					DPI_DONE_BIT | (uint32_t)(r->app_ids[j] & DPI_APP_MASK),
					DPI_DONE_BIT | DPI_APP_MASK);
			}
		}
	}
}

static void push_event(const char *ip, const char *mac, uint16_t app_id,
		       uint8_t cat_id, uint8_t hqos_cls, uint8_t blocked, const char *sni)
{
	dpi_event_t *ev = &g_events[g_event_head];
	memset(ev, 0, sizeof(*ev));
	ev->ts = time(NULL);
	if (ip) snprintf(ev->client_ip, sizeof(ev->client_ip), "%s", ip);
	if (mac) snprintf(ev->client_mac, sizeof(ev->client_mac), "%s", mac);
	const host_entry_t *h = lookup_host_by_ip(ev->client_ip);
	if (!h && ev->client_mac[0]) h = lookup_host_by_mac(ev->client_mac);
	if (h) {
		if (!ev->client_mac[0] && h->mac[0])
			snprintf(ev->client_mac, sizeof(ev->client_mac), "%s", h->mac);
		if (h->hostname[0])
			snprintf(ev->hostname, sizeof(ev->hostname), "%s", h->hostname);
	}
	ev->app_id = app_id;
	ev->cat_id = cat_id;
	ev->hqos_class = hqos_cls;
	ev->blocked = blocked;
	if (sni && *sni) snprintf(ev->sni, sizeof(ev->sni), "%s", sni);

	g_event_head = (g_event_head + 1) % MAX_EVENTS;
	if (g_event_count < MAX_EVENTS) g_event_count++;
}

/* ---------------- Flow Hash Table ---------------- */

static void free_flow_entry(flow_entry_t *fe)
{
	if (!fe) return;
	if (fe->ndpi_flow) ndpi_free_flow(fe->ndpi_flow);
	free(fe);
	if (g_flow_count > 0) g_flow_count--;
}

static void clear_all_flows(void)
{
	for (int i = 0; i < FLOW_BUCKETS; i++) {
		flow_entry_t *cur = g_flow_ht[i];
		while (cur) {
			flow_entry_t *nxt = cur->next;
			free_flow_entry(cur);
			cur = nxt;
		}
		g_flow_ht[i] = NULL;
	}
	g_flow_count = 0;
}

static void gc_idle_flows(uint64_t now_ms)
{
	for (int i = 0; i < FLOW_BUCKETS; i++) {
		flow_entry_t **pp = &g_flow_ht[i];
		while (*pp) {
			flow_entry_t *cur = *pp;
			if (now_ms - cur->last_seen_ms > 30000ULL) {
				*pp = cur->next;
				free_flow_entry(cur);
			} else {
				pp = &cur->next;
			}
		}
	}
}

static bool is_router_lan_ip_str(const char *ip)
{
	if (g_lan_ip_be == 0 || !ip || !*ip) return false;
	struct in_addr v4;
	if (inet_pton(AF_INET, ip, &v4) == 1)
		return v4.s_addr == g_lan_ip_be;
	return false;
}

static bool extract_packet_tuple(const uint8_t *pkt, int plen,
				 flow_key_t *out_key, uint8_t *out_src_is_a,
				 uint8_t *out_src_is_lan,
				 uint8_t *out_client_fam, uint8_t out_client_ip[16])
{
	if (plen < 20) return false;
	uint8_t ver = pkt[0] >> 4;
	uint8_t src[16], dst[16];
	uint16_t sport = 0, dport = 0;
	uint8_t proto = 0;
	uint8_t fam = 0;
	*out_src_is_lan = 0;
	memset(src, 0, sizeof(src));
	memset(dst, 0, sizeof(dst));

	if (ver == 4) {
		const struct iphdr *iph = (const struct iphdr *)pkt;
		int ihl = iph->ihl * 4;
		if (ihl < 20 || plen < ihl + 8) return false;
		proto = iph->protocol;
		if (proto != IPPROTO_TCP && proto != IPPROTO_UDP) return false;
		fam = AF_INET;
		memcpy(src, &iph->saddr, 4);
		memcpy(dst, &iph->daddr, 4);
		if (proto == IPPROTO_TCP) {
			if (plen < ihl + 20) return false;
			const struct tcphdr *th = (const struct tcphdr *)(pkt + ihl);
			sport = ntohs(th->source);
			dport = ntohs(th->dest);
		} else {
			const struct udphdr *uh = (const struct udphdr *)(pkt + ihl);
			sport = ntohs(uh->source);
			dport = ntohs(uh->dest);
		}
		if (is_lan_ipv4_be(iph->saddr)) {
			*out_src_is_lan = 1;
			*out_client_fam = AF_INET;
			memcpy(out_client_ip, &iph->saddr, 4);
		} else if (is_lan_ipv4_be(iph->daddr)) {
			*out_client_fam = AF_INET;
			memcpy(out_client_ip, &iph->daddr, 4);
		} else {
			*out_client_fam = AF_INET;
			memcpy(out_client_ip, &iph->saddr, 4);
		}
	} else if (ver == 6) {
		if (plen < 48) return false;
		const struct ip6_hdr *ip6 = (const struct ip6_hdr *)pkt;
		proto = ip6->ip6_nxt;
		if (proto != IPPROTO_TCP && proto != IPPROTO_UDP) return false;
		fam = AF_INET6;
		memcpy(src, &ip6->ip6_src, 16);
		memcpy(dst, &ip6->ip6_dst, 16);
		if (proto == IPPROTO_TCP) {
			if (plen < 60) return false;
			const struct tcphdr *th = (const struct tcphdr *)(pkt + 40);
			sport = ntohs(th->source);
			dport = ntohs(th->dest);
		} else {
			const struct udphdr *uh = (const struct udphdr *)(pkt + 40);
			sport = ntohs(uh->source);
			dport = ntohs(uh->dest);
		}
		char s_str[INET6_ADDRSTRLEN], d_str[INET6_ADDRSTRLEN];
		inet_ntop(AF_INET6, src, s_str, sizeof(s_str));
		inet_ntop(AF_INET6, dst, d_str, sizeof(d_str));
		*out_client_fam = AF_INET6;
		if (is_lan_ip_str(s_str)) {
			*out_src_is_lan = 1;
			memcpy(out_client_ip, src, 16);
		} else if (is_lan_ip_str(d_str)) {
			memcpy(out_client_ip, dst, 16);
		} else {
			memcpy(out_client_ip, src, 16);
		}
	} else {
		return false;
	}

	memset(out_key, 0, sizeof(*out_key));
	out_key->family = fam;
	out_key->proto = proto;

	int cmp = memcmp(src, dst, (fam == AF_INET) ? 4 : 16);
	if (cmp < 0 || (cmp == 0 && sport <= dport)) {
		memcpy(out_key->addr_a, src, 16);
		memcpy(out_key->addr_b, dst, 16);
		out_key->port_a = sport;
		out_key->port_b = dport;
		*out_src_is_a = 1;
	} else {
		memcpy(out_key->addr_a, dst, 16);
		memcpy(out_key->addr_b, src, 16);
		out_key->port_a = dport;
		out_key->port_b = sport;
		*out_src_is_a = 0;
	}
	return true;
}

static bool is_generic_transport_proto(uint16_t pid)
{
	return (pid == NDPI_PROTOCOL_UNKNOWN ||
		pid == NDPI_PROTOCOL_TLS ||
		pid == NDPI_PROTOCOL_QUIC ||
		pid == NDPI_PROTOCOL_HTTP ||
		pid == NDPI_PROTOCOL_HTTP2);
}

static int dpi_nfq_cb(struct nfq_q_handle *qh, struct nfgenmsg *nfmsg,
		      struct nfq_data *nfa, void *data)
{
	struct nfqnl_msg_packet_hdr *ph = nfq_get_msg_packet_hdr(nfa);
	if (!ph) return 0;

	uint32_t pkt_id = ntohl(ph->packet_id);
	uint32_t orig_mark = nfq_get_nfmark(nfa);

	unsigned char *payload = NULL;
	int plen = nfq_get_payload(nfa, &payload);
	if (plen <= 0 || !payload || !g_ndpi)
		return nfq_set_verdict2(qh, pkt_id, NF_ACCEPT, orig_mark, 0, NULL);

	g_total_pkts_inspected++;

	flow_key_t key;
	uint8_t src_is_a = 1;
	uint8_t src_is_lan = 0;
	uint8_t client_fam = AF_INET;
	uint8_t client_ip[16];
	memset(client_ip, 0, sizeof(client_ip));

	if (!extract_packet_tuple(payload, plen, &key, &src_is_a, &src_is_lan, &client_fam, client_ip)) {
		uint32_t done_mark = (orig_mark & DPI_PRESERVE_MASK) | DPI_DONE_BIT | (CAT_OTHER << DPI_CAT_SHIFT);
		return nfq_set_verdict2(qh, pkt_id, NF_ACCEPT, done_mark, 0, NULL);
	}

	uint32_t bkt = fnv1a_bytes(&key, sizeof(key)) % FLOW_BUCKETS;
	flow_entry_t *fe = NULL, **pp = &g_flow_ht[bkt];
	while (*pp) {
		if (memcmp(&(*pp)->key, &key, sizeof(key)) == 0) {
			fe = *pp;
			break;
		}
		pp = &(*pp)->next;
	}

	uint64_t now_ms = now_mono_ms();
	if (!fe) {
		if (g_flow_count >= MAX_INSPECT_FLOWS)
			gc_idle_flows(now_ms);
		if (g_flow_count >= MAX_INSPECT_FLOWS) {
			uint32_t done_mark = (orig_mark & DPI_PRESERVE_MASK) | DPI_DONE_BIT | (CAT_OTHER << DPI_CAT_SHIFT);
			return nfq_set_verdict2(qh, pkt_id, NF_ACCEPT, done_mark, 0, NULL);
		}
		fe = calloc(1, sizeof(*fe));
		if (!fe)
			return nfq_set_verdict2(qh, pkt_id, NF_ACCEPT, orig_mark, 0, NULL);
		fe->ndpi_flow = ndpi_flow_malloc(g_ndpi_flow_size);
		if (!fe->ndpi_flow) {
			free(fe);
			return nfq_set_verdict2(qh, pkt_id, NF_ACCEPT, orig_mark, 0, NULL);
		}
		memset(fe->ndpi_flow, 0, g_ndpi_flow_size);
		fe->key = key;
		fe->orig_is_a = src_is_a;
		fe->client_family = client_fam;
		memcpy(fe->client_ip, client_ip, 16);
		fe->next = g_flow_ht[bkt];
		g_flow_ht[bkt] = fe;
		pp = &g_flow_ht[bkt];
		g_flow_count++;
	}

	fe->last_seen_ms = now_ms;
	fe->pkts++;

	/* Record client MAC from LAN ingress packet */
	if (!fe->has_mac && src_is_lan) {
		struct nfqnl_msg_packet_hw *hw = nfq_get_packet_hw(nfa);
		if (hw && ntohs(hw->hw_addrlen) == 6) {
			memcpy(fe->client_mac, hw->hw_addr, 6);
			fe->has_mac = 1;
		}
	}

	struct ndpi_flow_input_info in_info;
	memset(&in_info, 0, sizeof(in_info));
	in_info.in_pkt_dir = (src_is_a == fe->orig_is_a) ? NDPI_IN_PKT_DIR_C_TO_S : NDPI_IN_PKT_DIR_S_TO_C;
	in_info.seen_flow_beginning = (fe->pkts == 1) ? 1 : 0;

	ndpi_protocol proto = ndpi_detection_process_packet(
		g_ndpi, fe->ndpi_flow, payload, (unsigned short)plen, now_ms, &in_info);

	bool specific_app = (proto.proto.app_protocol != NDPI_PROTOCOL_UNKNOWN &&
			     !is_generic_transport_proto(proto.proto.app_protocol));
	bool done = false;

	if (specific_app) {
		done = true;
	} else if (proto.state == NDPI_STATE_CLASSIFIED || proto.state == NDPI_STATE_MONITORING) {
		/* For generic TLS/QUIC/HTTP, keep checking a couple packets if SNI hasn't landed yet */
		if (!is_generic_transport_proto(proto.proto.master_protocol) ||
		    fe->ndpi_flow->host_server_name[0] != '\0' ||
		    fe->pkts >= 8) {
			done = true;
		}
	} else if (fe->pkts >= (uint16_t)g_cfg.max_inspect_packets) {
		proto = ndpi_detection_giveup(g_ndpi, fe->ndpi_flow);
		done = true;
	}

	if (!done) {
		/* Keep on CPU for next handshake packet; preserve non-DPI mark bits */
		return nfq_set_verdict2(qh, pkt_id, NF_ACCEPT, orig_mark & DPI_PRESERVE_MASK, 0, NULL);
	}

	/* Classification finalized */
	uint16_t app_id = proto.proto.app_protocol;
	if (app_id == NDPI_PROTOCOL_UNKNOWN)
		app_id = proto.proto.master_protocol;
	if (app_id >= MAX_APPS)
		app_id = 0;

	ndpi_protocol_category_t ndpi_cat = proto.category;
	if (ndpi_cat == NDPI_PROTOCOL_CATEGORY_UNSPECIFIED && app_id > 0)
		ndpi_cat = ndpi_get_proto_category(g_ndpi, proto);

	uint8_t cat_id = map_ndpi_category(app_id, ndpi_cat);

	char ip_str[INET6_ADDRSTRLEN] = "";
	char mac_str[20] = "";
	inet_ntop(fe->client_family, fe->client_ip, ip_str, sizeof(ip_str));
	if (fe->has_mac) {
		mac_to_str(fe->client_mac, mac_str);
	} else {
		const host_entry_t *h = lookup_host_by_ip(ip_str);
		if (h && h->mac[0])
			snprintf(mac_str, sizeof(mac_str), "%s", h->mac);
	}

	char sni[80] = "";
	if (fe->ndpi_flow->host_server_name[0]) {
		snprintf(sni, sizeof(sni), "%s", fe->ndpi_flow->host_server_name);
	}

	bool blocked = should_block_flow(app_id, cat_id, ip_str, mac_str);
	uint8_t hqos_cls = blocked ? 0 : resolve_hqos_class(app_id, cat_id);

	g_total_flows_classified++;
	if (app_id < MAX_APPS) {
		g_app_stats[app_id].last_cat = cat_id;
		g_app_stats[app_id].last_hqos = hqos_cls;
		if (blocked) g_app_stats[app_id].blocked_hits++;
	}
	if (blocked) {
		g_total_blocked_hits++;
		for (int i = 0; i < g_dev_count; i++) {
			if (strcmp(g_dev_stats[i].ip, ip_str) == 0) {
				g_dev_stats[i].blocked_hits++;
				break;
			}
		}
	}

	/* Record event for blocked flows or specific identified applications */
	if (blocked || (!is_generic_transport_proto(app_id) && app_id != NDPI_PROTOCOL_DNS)) {
		push_event(ip_str, mac_str, app_id, cat_id, hqos_cls, blocked ? 1 : 0, sni);
	}

	uint32_t new_mark = (orig_mark & DPI_PRESERVE_MASK) |
			    DPI_DONE_BIT |
			    (blocked ? DPI_BLOCK_BIT : 0U) |
			    (((uint32_t)cat_id & 0xFU) << DPI_CAT_SHIFT) |
			    (((uint32_t)hqos_cls & 0xFU) << DPI_HQOS_SHIFT) |
			    ((uint32_t)app_id & DPI_APP_MASK);

	/* Remove and free nDPI flow state immediately to minimize RAM */
	*pp = fe->next;
	free_flow_entry(fe);

	/* Return NF_ACCEPT with new_mark so nftables copies meta mark -> ct mark
	 * and then enforces TCP RST / UDP drop if DPI_BLOCK_BIT is set. */
	return nfq_set_verdict2(qh, pkt_id, NF_ACCEPT, new_mark, 0, NULL);
}

/* ---------------- Conntrack MIB Stats Aggregator ---------------- */

static void reset_all_stats(void)
{
	memset(g_app_stats, 0, sizeof(g_app_stats));
	memset(g_cat_stats, 0, sizeof(g_cat_stats));
	memset(g_dev_stats, 0, sizeof(g_dev_stats));
	g_dev_count = 0;
	g_event_head = 0;
	g_event_count = 0;
	g_total_blocked_hits = 0;
	syslog(LOG_INFO, "DPI traffic statistics reset");
}

static dev_stat_t *get_or_add_dev(const char *ip)
{
	for (int i = 0; i < g_dev_count; i++) {
		if (strcmp(g_dev_stats[i].ip, ip) == 0)
			return &g_dev_stats[i];
	}
	if (g_dev_count >= MAX_DEVS) return NULL;
	dev_stat_t *d = &g_dev_stats[g_dev_count++];
	memset(d, 0, sizeof(*d));
	snprintf(d->ip, sizeof(d->ip), "%s", ip);
	return d;
}

static void add_dev_app_delta(dev_stat_t *d, uint16_t app_id, uint8_t cat_id,
			      uint64_t drx, uint64_t dtx)
{
	if (!d) return;
	for (int i = 0; i < d->app_count; i++) {
		if (d->apps[i].app_id == app_id) {
			d->apps[i].rx_bytes += drx;
			d->apps[i].tx_bytes += dtx;
			d->apps[i].rx_window += drx;
			d->apps[i].tx_window += dtx;
			if (cat_id) d->apps[i].cat_id = cat_id;
			return;
		}
	}
	int slot = -1;
	if (d->app_count < MAX_DEV_APPS) {
		slot = d->app_count++;
	} else {
		/* Replace smallest entry */
		uint64_t min_b = UINT64_MAX;
		for (int i = 0; i < MAX_DEV_APPS; i++) {
			uint64_t tot = d->apps[i].rx_bytes + d->apps[i].tx_bytes;
			if (tot < min_b) { min_b = tot; slot = i; }
		}
	}
	if (slot >= 0) {
		memset(&d->apps[slot], 0, sizeof(d->apps[slot]));
		d->apps[slot].app_id = app_id;
		d->apps[slot].cat_id = cat_id;
		d->apps[slot].rx_bytes = drx;
		d->apps[slot].tx_bytes = dtx;
		d->apps[slot].rx_window = drx;
		d->apps[slot].tx_window = dtx;
	}
}

static ct_entry_t *get_or_add_ct(const char *key, uint32_t gen)
{
	uint32_t h = fnv1a_bytes(key, strlen(key));
	uint32_t bkt = h % CT_BUCKETS;
	ct_entry_t *c = g_ct_ht[bkt];
	while (c) {
		if (c->hash == h && strcmp(c->key, key) == 0) {
			c->gen = gen;
			return c;
		}
		c = c->next;
	}
	c = calloc(1, sizeof(*c));
	if (!c) return NULL;
	c->hash = h;
	snprintf(c->key, sizeof(c->key), "%s", key);
	c->gen = gen;
	c->next = g_ct_ht[bkt];
	g_ct_ht[bkt] = c;
	return c;
}

static void gc_ct_entries(uint32_t gen)
{
	for (int i = 0; i < CT_BUCKETS; i++) {
		ct_entry_t **pp = &g_ct_ht[i];
		while (*pp) {
			if ((*pp)->gen != gen) {
				ct_entry_t *dead = *pp;
				*pp = dead->next;
				free(dead);
			} else {
				pp = &(*pp)->next;
			}
		}
	}
}

static void clear_all_ct(void)
{
	for (int i = 0; i < CT_BUCKETS; i++) {
		ct_entry_t *c = g_ct_ht[i];
		while (c) {
			ct_entry_t *n = c->next;
			free(c);
			c = n;
		}
		g_ct_ht[i] = NULL;
	}
}

static int cmp_dev_app_desc(const void *a, const void *b)
{
	const dev_app_stat_t *x = (const dev_app_stat_t *)a;
	const dev_app_stat_t *y = (const dev_app_stat_t *)b;
	uint64_t tx = x->rx_bytes + x->tx_bytes;
	uint64_t ty = y->rx_bytes + y->tx_bytes;
	if (ty > tx) return 1;
	if (ty < tx) return -1;
	return 0;
}

static void poll_conntrack_and_write_stats(uint64_t elapsed_ms)
{
	time_t now = time(NULL);
	struct tm lt;
	localtime_r(&now, &lt);
	if (g_stats_yday != -1 && g_stats_yday != lt.tm_yday) {
		reset_all_stats();
	}
	g_stats_yday = lt.tm_yday;

	refresh_lan_subnet();
	refresh_host_cache();

	/* Reset per-interval windows and active flow counts */
	for (int i = 0; i < MAX_APPS; i++) {
		g_app_stats[i].rx_window = 0;
		g_app_stats[i].tx_window = 0;
		g_app_stats[i].active_flows = 0;
		g_app_stats[i].offloaded_flows = 0;
	}
	for (int i = 0; i < MAX_CATS; i++) {
		g_cat_stats[i].rx_window = 0;
		g_cat_stats[i].tx_window = 0;
		g_cat_stats[i].active_flows = 0;
	}
	for (int i = 0; i < g_dev_count; i++) {
		g_dev_stats[i].rx_window = 0;
		g_dev_stats[i].tx_window = 0;
		g_dev_stats[i].active_flows = 0;
		for (int j = 0; j < g_dev_stats[i].app_count; j++) {
			g_dev_stats[i].apps[j].rx_window = 0;
			g_dev_stats[i].apps[j].tx_window = 0;
		}
	}

	g_active_dpi_flows = 0;
	g_offloaded_dpi_flows = 0;
	g_ct_gen++;

	FILE *fp = fopen("/proc/net/nf_conntrack", "r");
	if (fp) {
		char line[1024];
		while (fgets(line, sizeof(line), fp)) {
			char proto_name[16] = "";
			char src1[INET6_ADDRSTRLEN] = "", dst1[INET6_ADDRSTRLEN] = "";
			char src2[INET6_ADDRSTRLEN] = "";
			uint32_t sp1 = 0, dp1 = 0;
			uint64_t b1 = 0, b2 = 0;
			uint32_t mark = 0;
			int src_seen = 0, dst_seen = 0, sp_seen = 0, dp_seen = 0, b_seen = 0;
			bool is_offload = (strstr(line, "[OFFLOAD]") != NULL ||
					   strstr(line, "[HW_OFFLOAD]") != NULL);

			char *save = NULL;
			char *tok = strtok_r(line, " \t\r\n", &save);
			int field = 0;
			while (tok) {
				if (field == 2) {
					snprintf(proto_name, sizeof(proto_name), "%s", tok);
				} else if (strncmp(tok, "src=", 4) == 0) {
					if (src_seen == 0) snprintf(src1, sizeof(src1), "%s", tok + 4);
					else if (src_seen == 1) snprintf(src2, sizeof(src2), "%s", tok + 4);
					src_seen++;
				} else if (strncmp(tok, "dst=", 4) == 0) {
					if (dst_seen == 0) snprintf(dst1, sizeof(dst1), "%s", tok + 4);
					dst_seen++;
				} else if (strncmp(tok, "sport=", 6) == 0) {
					if (sp_seen == 0) sp1 = (uint32_t)strtoul(tok + 6, NULL, 10);
					sp_seen++;
				} else if (strncmp(tok, "dport=", 6) == 0) {
					if (dp_seen == 0) dp1 = (uint32_t)strtoul(tok + 6, NULL, 10);
					dp_seen++;
				} else if (strncmp(tok, "bytes=", 6) == 0) {
					if (b_seen == 0) b1 = strtoull(tok + 6, NULL, 10);
					else if (b_seen == 1) b2 = strtoull(tok + 6, NULL, 10);
					b_seen++;
				} else if (strncmp(tok, "mark=", 5) == 0) {
					mark = (uint32_t)strtoul(tok + 5, NULL, 10);
				}
				field++;
				tok = strtok_r(NULL, " \t\r\n", &save);
			}

			if (strcmp(proto_name, "tcp") != 0 && strcmp(proto_name, "udp") != 0)
				continue;
			if (!src1[0] || !dst1[0] || b_seen < 2)
				continue;

			if (is_router_lan_ip_str(src1) || is_router_lan_ip_str(dst1))
				continue; /* skip router-local management/DNS traffic */
			if (is_lan_ip_str(src1) && is_lan_ip_str(dst1))
				continue; /* skip intra-LAN traffic */

			const char *client_ip = NULL;
			uint64_t tx_bytes = 0, rx_bytes = 0;
			if (is_lan_ip_str(src1)) {
				client_ip = src1;
				tx_bytes = b1;
				rx_bytes = b2;
			} else if (is_lan_ip_str(src2)) {
				client_ip = src2;
				tx_bytes = b2;
				rx_bytes = b1;
			} else {
				continue; /* not a LAN-client forwarded flow */
			}

			uint16_t app_id = 0;
			uint8_t cat_id = CAT_OTHER;
			uint8_t hqos_cls = 0;
			if (mark & DPI_DONE_BIT) {
				app_id = (uint16_t)(mark & DPI_APP_MASK);
				cat_id = (uint8_t)((mark & DPI_CAT_MASK) >> DPI_CAT_SHIFT);
				hqos_cls = (uint8_t)((mark & DPI_HQOS_MASK) >> DPI_HQOS_SHIFT);
				if (cat_id < 1 || cat_id >= MAX_CATS) cat_id = CAT_OTHER;
				g_active_dpi_flows++;
				if (is_offload) g_offloaded_dpi_flows++;
			}

			char ckey[128];
			snprintf(ckey, sizeof(ckey), "%s|%s|%u|%s|%u",
				 proto_name, src1, sp1, dst1, dp1);
			ct_entry_t *ce = get_or_add_ct(ckey, g_ct_gen);
			if (!ce) continue;

			uint64_t dtx = (tx_bytes >= ce->prev_tx) ? (tx_bytes - ce->prev_tx) : tx_bytes;
			uint64_t drx = (rx_bytes >= ce->prev_rx) ? (rx_bytes - ce->prev_rx) : rx_bytes;
			/* Sanity cap: skip bogus >2GB single-2s jumps if counter wrapped */
			if (dtx > (2ULL << 30)) dtx = 0;
			if (drx > (2ULL << 30)) drx = 0;
			ce->prev_tx = tx_bytes;
			ce->prev_rx = rx_bytes;

			if (app_id < MAX_APPS) {
				g_app_stats[app_id].active_flows++;
				if (is_offload) g_app_stats[app_id].offloaded_flows++;
				g_app_stats[app_id].rx_bytes_total += drx;
				g_app_stats[app_id].tx_bytes_total += dtx;
				g_app_stats[app_id].rx_window += drx;
				g_app_stats[app_id].tx_window += dtx;
				if (cat_id) g_app_stats[app_id].last_cat = cat_id;
				if (hqos_cls) g_app_stats[app_id].last_hqos = hqos_cls;
			}

			g_cat_stats[cat_id].active_flows++;
			g_cat_stats[cat_id].rx_bytes_total += drx;
			g_cat_stats[cat_id].tx_bytes_total += dtx;
			g_cat_stats[cat_id].rx_window += drx;
			g_cat_stats[cat_id].tx_window += dtx;

			dev_stat_t *ds = get_or_add_dev(client_ip);
			if (ds) {
				const host_entry_t *he = lookup_host_by_ip(client_ip);
				if (he) {
					if (he->mac[0]) snprintf(ds->mac, sizeof(ds->mac), "%s", he->mac);
					if (he->hostname[0]) snprintf(ds->hostname, sizeof(ds->hostname), "%s", he->hostname);
				}
				ds->active_flows++;
				ds->rx_bytes_total += drx;
				ds->tx_bytes_total += dtx;
				ds->rx_window += drx;
				ds->tx_window += dtx;
				if (drx > 0 || dtx > 0 || (mark & DPI_DONE_BIT))
					add_dev_app_delta(ds, app_id, cat_id, drx, dtx);
			}
		}
		fclose(fp);
	}

	gc_ct_entries(g_ct_gen);

	if (elapsed_ms < 500) elapsed_ms = 2000;
	uint64_t total_rx_bps = 0, total_tx_bps = 0;

	for (int i = 0; i < MAX_APPS; i++) {
		g_app_stats[i].rx_bps = (g_app_stats[i].rx_window * 1000ULL) / elapsed_ms;
		g_app_stats[i].tx_bps = (g_app_stats[i].tx_window * 1000ULL) / elapsed_ms;
	}
	for (int i = 1; i < MAX_CATS; i++) {
		g_cat_stats[i].rx_bps = (g_cat_stats[i].rx_window * 1000ULL) / elapsed_ms;
		g_cat_stats[i].tx_bps = (g_cat_stats[i].tx_window * 1000ULL) / elapsed_ms;
		total_rx_bps += g_cat_stats[i].rx_bps;
		total_tx_bps += g_cat_stats[i].tx_bps;
	}
	for (int i = 0; i < g_dev_count; i++) {
		g_dev_stats[i].rx_bps = (g_dev_stats[i].rx_window * 1000ULL) / elapsed_ms;
		g_dev_stats[i].tx_bps = (g_dev_stats[i].tx_window * 1000ULL) / elapsed_ms;
		for (int j = 0; j < g_dev_stats[i].app_count; j++) {
			g_dev_stats[i].apps[j].rx_bps = (g_dev_stats[i].apps[j].rx_window * 1000ULL) / elapsed_ms;
			g_dev_stats[i].apps[j].tx_bps = (g_dev_stats[i].apps[j].tx_window * 1000ULL) / elapsed_ms;
		}
	}

	/* Serialize JSON snapshot atomically */
	struct json_object *root = json_object_new_object();
	json_object_object_add(root, "timestamp", json_object_new_int64((int64_t)now));
	json_object_object_add(root, "uptime", json_object_new_int64((int64_t)(now - g_start_time)));
	json_object_object_add(root, "ndpi_protocols", json_object_new_int((int)(g_ndpi ? ndpi_get_num_protocols(g_ndpi) : 0)));
	json_object_object_add(root, "delay_packets", json_object_new_int(g_cfg.delay_packets));
	json_object_object_add(root, "max_inspect_packets", json_object_new_int(g_cfg.max_inspect_packets));
	json_object_object_add(root, "hqos_enable", json_object_new_int(g_cfg.hqos_enable));
	json_object_object_add(root, "inspecting_flows", json_object_new_int(g_flow_count));
	json_object_object_add(root, "active_dpi_flows", json_object_new_int((int)g_active_dpi_flows));
	json_object_object_add(root, "offloaded_dpi_flows", json_object_new_int((int)g_offloaded_dpi_flows));
	json_object_object_add(root, "total_pkts_inspected", json_object_new_int64((int64_t)g_total_pkts_inspected));
	json_object_object_add(root, "total_flows_classified", json_object_new_int64((int64_t)g_total_flows_classified));
	json_object_object_add(root, "total_blocked_hits", json_object_new_int64((int64_t)g_total_blocked_hits));
	json_object_object_add(root, "total_rx_bps", json_object_new_int64((int64_t)total_rx_bps));
	json_object_object_add(root, "total_tx_bps", json_object_new_int64((int64_t)total_tx_bps));

	/* Categories array */
	struct json_object *jcats = json_object_new_array();
	for (int i = 1; i < MAX_CATS; i++) {
		struct json_object *c = json_object_new_object();
		json_object_object_add(c, "id", json_object_new_int(i));
		json_object_object_add(c, "key", json_object_new_string(CAT_KEYS[i]));
		json_object_object_add(c, "name", json_object_new_string(CAT_NAMES_ZH[i]));
		json_object_object_add(c, "hqos_class", json_object_new_int(g_cfg.cat_hqos[i]));
		json_object_object_add(c, "active_flows", json_object_new_int((int)g_cat_stats[i].active_flows));
		json_object_object_add(c, "rx_bps", json_object_new_int64((int64_t)g_cat_stats[i].rx_bps));
		json_object_object_add(c, "tx_bps", json_object_new_int64((int64_t)g_cat_stats[i].tx_bps));
		json_object_object_add(c, "rx_bytes", json_object_new_int64((int64_t)g_cat_stats[i].rx_bytes_total));
		json_object_object_add(c, "tx_bytes", json_object_new_int64((int64_t)g_cat_stats[i].tx_bytes_total));
		json_object_array_add(jcats, c);
	}
	json_object_object_add(root, "categories", jcats);

	/* Apps array (all apps with non-zero bytes, active flows, or blocked hits) */
	struct json_object *japps = json_object_new_array();
	for (int i = 0; i < MAX_APPS; i++) {
		const app_stat_t *as = &g_app_stats[i];
		if (as->rx_bytes_total == 0 && as->tx_bytes_total == 0 &&
		    as->active_flows == 0 && as->blocked_hits == 0)
			continue;
		uint8_t cid = as->last_cat ? as->last_cat : CAT_OTHER;
		uint8_t hcls = as->last_hqos ? as->last_hqos : resolve_hqos_class((uint16_t)i, cid);
		struct json_object *a = json_object_new_object();
		json_object_object_add(a, "app_id", json_object_new_int(i));
		json_object_object_add(a, "proto", json_object_new_string(get_proto_raw_name((uint16_t)i)));
		json_object_object_add(a, "name", json_object_new_string(get_proto_display_name((uint16_t)i)));
		json_object_object_add(a, "cat_id", json_object_new_int(cid));
		json_object_object_add(a, "cat_name", json_object_new_string(CAT_NAMES_ZH[cid]));
		json_object_object_add(a, "hqos_class", json_object_new_int(hcls));
		json_object_object_add(a, "active_flows", json_object_new_int((int)as->active_flows));
		json_object_object_add(a, "offloaded_flows", json_object_new_int((int)as->offloaded_flows));
		json_object_object_add(a, "rx_bps", json_object_new_int64((int64_t)as->rx_bps));
		json_object_object_add(a, "tx_bps", json_object_new_int64((int64_t)as->tx_bps));
		json_object_object_add(a, "rx_bytes", json_object_new_int64((int64_t)as->rx_bytes_total));
		json_object_object_add(a, "tx_bytes", json_object_new_int64((int64_t)as->tx_bytes_total));
		json_object_object_add(a, "blocked_hits", json_object_new_int64((int64_t)as->blocked_hits));
		json_object_array_add(japps, a);
	}
	json_object_object_add(root, "apps", japps);

	/* Devices array */
	struct json_object *jdevs = json_object_new_array();
	for (int i = 0; i < g_dev_count; i++) {
		dev_stat_t *d = &g_dev_stats[i];
		if (d->rx_bytes_total == 0 && d->tx_bytes_total == 0 &&
		    d->active_flows == 0 && d->blocked_hits == 0)
			continue;
		if (d->app_count > 1)
			qsort(d->apps, (size_t)d->app_count, sizeof(dev_app_stat_t), cmp_dev_app_desc);

		struct json_object *jd = json_object_new_object();
		json_object_object_add(jd, "ip", json_object_new_string(d->ip));
		json_object_object_add(jd, "mac", json_object_new_string(d->mac));
		json_object_object_add(jd, "hostname", json_object_new_string(d->hostname[0] ? d->hostname : d->ip));
		json_object_object_add(jd, "active_flows", json_object_new_int((int)d->active_flows));
		json_object_object_add(jd, "rx_bps", json_object_new_int64((int64_t)d->rx_bps));
		json_object_object_add(jd, "tx_bps", json_object_new_int64((int64_t)d->tx_bps));
		json_object_object_add(jd, "rx_bytes", json_object_new_int64((int64_t)d->rx_bytes_total));
		json_object_object_add(jd, "tx_bytes", json_object_new_int64((int64_t)d->tx_bytes_total));
		json_object_object_add(jd, "blocked_hits", json_object_new_int64((int64_t)d->blocked_hits));

		struct json_object *jtop = json_object_new_array();
		int lim = d->app_count < 6 ? d->app_count : 6;
		for (int j = 0; j < lim; j++) {
			struct json_object *ta = json_object_new_object();
			json_object_object_add(ta, "app_id", json_object_new_int(d->apps[j].app_id));
			json_object_object_add(ta, "name", json_object_new_string(get_proto_display_name(d->apps[j].app_id)));
			json_object_object_add(ta, "bytes", json_object_new_int64((int64_t)(d->apps[j].rx_bytes + d->apps[j].tx_bytes)));
			json_object_object_add(ta, "bps", json_object_new_int64((int64_t)(d->apps[j].rx_bps + d->apps[j].tx_bps)));
			json_object_array_add(jtop, ta);
		}
		json_object_object_add(jd, "top_apps", jtop);
		json_object_array_add(jdevs, jd);
	}
	json_object_object_add(root, "devices", jdevs);

	/* Recent events (newest first) */
	struct json_object *jevs = json_object_new_array();
	for (int k = 0; k < g_event_count; k++) {
		int idx = (g_event_head - 1 - k + MAX_EVENTS) % MAX_EVENTS;
		const dpi_event_t *ev = &g_events[idx];
		struct json_object *je = json_object_new_object();
		json_object_object_add(je, "ts", json_object_new_int64((int64_t)ev->ts));
		json_object_object_add(je, "ip", json_object_new_string(ev->client_ip));
		json_object_object_add(je, "mac", json_object_new_string(ev->client_mac));
		json_object_object_add(je, "hostname", json_object_new_string(ev->hostname[0] ? ev->hostname : ev->client_ip));
		json_object_object_add(je, "app_id", json_object_new_int(ev->app_id));
		json_object_object_add(je, "app", json_object_new_string(get_proto_display_name(ev->app_id)));
		json_object_object_add(je, "cat", json_object_new_string(CAT_NAMES_ZH[ev->cat_id < MAX_CATS ? ev->cat_id : CAT_OTHER]));
		json_object_object_add(je, "hqos_class", json_object_new_int(ev->hqos_class));
		json_object_object_add(je, "blocked", json_object_new_int(ev->blocked));
		json_object_object_add(je, "sni", json_object_new_string(ev->sni));
		json_object_array_add(jevs, je);
	}
	json_object_object_add(root, "events", jevs);

	const char *js = json_object_to_json_string_ext(root, JSON_C_TO_STRING_PLAIN);
	FILE *out = fopen(STATS_JSON_TMP, "w");
	if (out) {
		fputs(js, out);
		fputc('\n', out);
		fclose(out);
		rename(STATS_JSON_TMP, STATS_JSON_PATH);
	}
	json_object_put(root);
}

/* ---------------- Signal handlers & main loop ---------------- */

static void on_signal(int sig)
{
	if (sig == SIGINT || sig == SIGTERM) g_running = 0;
	else if (sig == SIGHUP) g_reload_cfg = 1;
	else if (sig == SIGUSR1) g_reset_stats = 1;
}

int main(int argc, char **argv)
{
	int cli_qnum = -1;
	int cli_max_inspect = -1;
	int opt;
	while ((opt = getopt(argc, argv, "q:m:")) != -1) {
		switch (opt) {
		case 'q': cli_qnum = atoi(optarg); break;
		case 'm': cli_max_inspect = atoi(optarg); break;
		default: break;
		}
	}

	openlog("mtk-dpid", LOG_PID, LOG_DAEMON);
	g_start_time = time(NULL);

	struct sigaction sa;
	memset(&sa, 0, sizeof(sa));
	sa.sa_handler = on_signal;
	sigaction(SIGINT, &sa, NULL);
	sigaction(SIGTERM, &sa, NULL);
	sigaction(SIGHUP, &sa, NULL);
	sigaction(SIGUSR1, &sa, NULL);
	signal(SIGPIPE, SIG_IGN);

	if (init_ndpi_engine() != 0)
		return 1;

	load_uci_config(cli_qnum, cli_max_inspect);
	refresh_lan_subnet();
	refresh_host_cache();
	write_catalog_json();
	evict_existing_blocked_flows();

	struct nfq_handle *h = nfq_open();
	if (!h) {
		syslog(LOG_ERR, "nfq_open() failed");
		return 1;
	}
	nfq_unbind_pf(h, AF_INET);
	nfq_unbind_pf(h, AF_INET6);
	if (nfq_bind_pf(h, AF_INET) < 0)
		syslog(LOG_WARNING, "nfq_bind_pf(AF_INET) failed");
	if (nfq_bind_pf(h, AF_INET6) < 0)
		syslog(LOG_WARNING, "nfq_bind_pf(AF_INET6) failed");

	struct nfq_q_handle *qh = nfq_create_queue(h, (uint16_t)g_cfg.queue_num, &dpi_nfq_cb, NULL);
	if (!qh) {
		syslog(LOG_ERR, "nfq_create_queue(%d) failed", g_cfg.queue_num);
		nfq_close(h);
		return 1;
	}

	if (nfq_set_mode(qh, NFQNL_COPY_PACKET, 2048) < 0) {
		syslog(LOG_ERR, "nfq_set_mode() failed");
		nfq_destroy_queue(qh);
		nfq_close(h);
		return 1;
	}

	nfq_set_queue_maxlen(qh, 4096);
#ifdef NFQA_CFG_F_FAIL_OPEN
	nfq_set_queue_flags(qh, NFQA_CFG_F_FAIL_OPEN, NFQA_CFG_F_FAIL_OPEN);
#endif
	nfnl_rcvbufsiz(nfq_nfnlh(h), 1024 * 1024);

	int fd = nfq_fd(h);
	int flags = fcntl(fd, F_GETFL, 0);
	if (flags >= 0) fcntl(fd, F_SETFL, flags | O_NONBLOCK);

	/* Avoid ENOBUFS notifications stalling the queue */
#if defined(SOL_NETLINK) && defined(NETLINK_NO_ENOBUFS)
	int no_enobufs = 1;
	setsockopt(fd, SOL_NETLINK, NETLINK_NO_ENOBUFS, &no_enobufs, sizeof(no_enobufs));
#endif

	syslog(LOG_INFO, "mtk-dpid started on NFQUEUE %d (max_inspect=%d, filters=%d, app_hqos=%d)",
	       g_cfg.queue_num, g_cfg.max_inspect_packets, g_cfg.filter_count, g_cfg.app_hqos_count);

	uint8_t buf[65536] __attribute__((aligned));
	g_last_tick_ms = now_mono_ms();
	uint64_t last_gc_ms = g_last_tick_ms;

	poll_conntrack_and_write_stats(2000);

	while (g_running) {
		if (g_reload_cfg) {
			g_reload_cfg = 0;
			syslog(LOG_INFO, "Reloading nDPI custom protocols & UCI config");
			clear_all_flows();
			if (init_ndpi_engine() == 0) {
				load_uci_config(cli_qnum, cli_max_inspect);
				write_catalog_json();
				evict_existing_blocked_flows();
			}
		}
		if (g_reset_stats) {
			g_reset_stats = 0;
			reset_all_stats();
			poll_conntrack_and_write_stats(2000);
		}

		struct pollfd pfd;
		pfd.fd = fd;
		pfd.events = POLLIN;
		pfd.revents = 0;

		int pr = poll(&pfd, 1, 500);
		if (pr > 0 && (pfd.revents & POLLIN)) {
			for (int batch = 0; batch < 128; batch++) {
				ssize_t rv = recv(fd, buf, sizeof(buf), 0);
				if (rv > 0) {
					nfq_handle_packet(h, (char *)buf, (int)rv);
				} else {
					if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)
						break;
					break;
				}
			}
		}

		uint64_t now_ms = now_mono_ms();
		if (now_ms - g_last_tick_ms >= 2000ULL) {
			poll_conntrack_and_write_stats(now_ms - g_last_tick_ms);
			g_last_tick_ms = now_ms;
		}
		if (now_ms - last_gc_ms >= 5000ULL) {
			gc_idle_flows(now_ms);
			last_gc_ms = now_ms;
		}
	}

	syslog(LOG_INFO, "mtk-dpid shutting down");
	nfq_destroy_queue(qh);
	nfq_close(h);
	clear_all_flows();
	clear_all_ct();
	if (g_ndpi) ndpi_exit_detection_module(g_ndpi);
	closelog();
	return 0;
}
