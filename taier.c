/* taier — 信通院全球网测（GlobalSpeed）三网节点测速，面向 OpenWrt 的轻量实现（MIT）
 * 协议参考 Lowendaff/lowendaff_bench (network.taier) 与 MiaM1ku/taierspeedtest；节点表来自 Lowendaff/bench_data。
 * 单线程 poll 事件循环，无 TLS、无第三方库，musl 静态编译。 */
#define _GNU_SOURCE
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#ifdef __APPLE__ /* macOS：没有 SOCK_NONBLOCK / MSG_NOSIGNAL / SIOCOUTQ / SO_BINDTODEVICE，换成对应的写法 */
#include <net/if.h>
#undef MSG_NOSIGNAL
#define MSG_NOSIGNAL 0 /* 老系统不支持；已经忽略 SIGPIPE，并对每个连接设了 SO_NOSIGPIPE */
#undef MSG_TRUNC
#define MSG_TRUNC 0    /* TCP 不支持丢弃式读取，照常读进缓冲区 */
#else
#include <linux/sockios.h>
#endif

struct node { uint32_t ip; uint16_t port; uint8_t op; };
#include "nodes.h"

/* 运行时的节点地址：IPv4 或 IPv6 */
struct ep { uint8_t a[16]; uint16_t port; uint8_t op, v6; };

static struct ep ep4(uint32_t ip, int port, int op) {
	struct ep e = {{(uint8_t)(ip >> 24), (uint8_t)(ip >> 16), (uint8_t)(ip >> 8), (uint8_t)ip}, (uint16_t)port, (uint8_t)op, 0};
	return e;
}

/* 文本地址（v4 或 v6）→ ep，成功返回 1 */
static int ep_parse(const char *s, int port, int op, struct ep *e) {
	memset(e, 0, sizeof *e);
	e->port = port, e->op = op;
	e->v6 = strchr(s, ':') != NULL;
	return inet_pton(e->v6 ? AF_INET6 : AF_INET, s, e->a) == 1;
}

static const char *ep_addr(const struct ep *e, char *b, size_t n) {
	inet_ntop(e->v6 ? AF_INET6 : AF_INET, e->a, b, n);
	return b;
}

/* HTTP Host 头用的 "地址:端口"，v6 加方括号 */
static void ep_host(const struct ep *e, char *b, size_t n) {
	char a[48];
	snprintf(b, n, e->v6 ? "[%s]:%d" : "%s:%d", ep_addr(e, a, sizeof a), e->port);
}

#define VERSION "0.9.2"
#define MAXS 32
#define MAXCAND 3
#define UA_DOWN "Mozilla/5.0 (Windows NT 10.0; WOW64) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/100.0.4896.60 Safari/537.36"
#define UA_UP "Dalvik/1.6.0 (Linux; U; Android 4.2.2; GT-I9505 Build/JDQ39)"
#define BOUNDARY "00content0boundary00"
#define UP_CLEN 900000000LL

static const char *OPNAME[] = {"电信", "联通", "移动", "教育", "广电", "其他"};
static const char *OPCODE[] = {"ct", "cu", "cm", "edu", "cbn", "other"};

static int g_streams = 8, g_tty, g_dir = 3; /* bit0 下行 bit1 上行 */
static int g_json, g_slot; /* -j：每行一个 JSON 事件，给 LuCI 界面用 */
static int g_v6;                   /* -6：用 IPv6 节点 */
static int g_single;               /* -S：多线程测完再用 1 条连接测一轮，对照 */
static const char *g_dirname = "down";
static double g_s1d = -1, g_s1u = -1; /* 当前节点的单线程结果 */
static double g_secs = 4, g_warm = 1;
static const char *g_ifname;
static volatile sig_atomic_t g_stop;
static char g_junk[1 << 18];
static char g_chunk[1 << 16];

static double now(void) {
	struct timespec t;
	clock_gettime(CLOCK_MONOTONIC, &t);
	return t.tv_sec + t.tv_nsec / 1e9;
}

/* ---------- MD5（RFC 1321） ---------- */
static void md5_hex(const char *s, char out[33]) {
	static const uint32_t K[64] = {
		0xd76aa478,0xe8c7b756,0x242070db,0xc1bdceee,0xf57c0faf,0x4787c62a,0xa8304613,0xfd469501,
		0x698098d8,0x8b44f7af,0xffff5bb1,0x895cd7be,0x6b901122,0xfd987193,0xa679438e,0x49b40821,
		0xf61e2562,0xc040b340,0x265e5a51,0xe9b6c7aa,0xd62f105d,0x02441453,0xd8a1e681,0xe7d3fbc8,
		0x21e1cde6,0xc33707d6,0xf4d50d87,0x455a14ed,0xa9e3e905,0xfcefa3f8,0x676f02d9,0x8d2a4c8a,
		0xfffa3942,0x8771f681,0x6d9d6122,0xfde5380c,0xa4beea44,0x4bdecfa9,0xf6bb4b60,0xbebfbc70,
		0x289b7ec6,0xeaa127fa,0xd4ef3085,0x04881d05,0xd9d4d039,0xe6db99e5,0x1fa27cf8,0xc4ac5665,
		0xf4292244,0x432aff97,0xab9423a7,0xfc93a039,0x655b59c3,0x8f0ccc92,0xffeff47d,0x85845dd1,
		0x6fa87e4f,0xfe2ce6e0,0xa3014314,0x4e0811a1,0xf7537e82,0xbd3af235,0x2ad7d2bb,0xeb86d391};
	static const uint8_t R[16] = {7,12,17,22,5,9,14,20,4,11,16,23,6,10,15,21};
	uint32_t h[4] = {0x67452301, 0xefcdab89, 0x98badcfe, 0x10325476};
	size_t len = strlen(s), n = ((len + 8) / 64 + 1) * 64;
	uint8_t msg[256] = {0};
	if (n > sizeof msg) return; /* 输入都远小于 200 字节 */
	memcpy(msg, s, len);
	msg[len] = 0x80;
	uint64_t bits = (uint64_t)len * 8;
	for (int i = 0; i < 8; i++) msg[n - 8 + i] = bits >> (8 * i);
	for (size_t off = 0; off < n; off += 64) {
		uint32_t m[16], a = h[0], b = h[1], c = h[2], d = h[3];
		for (int i = 0; i < 16; i++)
			m[i] = msg[off + i * 4] | msg[off + i * 4 + 1] << 8 | msg[off + i * 4 + 2] << 16 | (uint32_t)msg[off + i * 4 + 3] << 24;
		for (int i = 0; i < 64; i++) {
			uint32_t f; int g;
			if (i < 16) f = (b & c) | (~b & d), g = i;
			else if (i < 32) f = (d & b) | (~d & c), g = (5 * i + 1) & 15;
			else if (i < 48) f = b ^ c ^ d, g = (3 * i + 5) & 15;
			else f = c ^ (b | ~d), g = (7 * i) & 15;
			uint32_t t = d, x = a + f + K[i] + m[g];
			int r = R[(i / 16) * 4 + (i & 3)];
			d = c; c = b; b += (x << r) | (x >> (32 - r)); a = t;
		}
		h[0] += a; h[1] += b; h[2] += c; h[3] += d;
	}
	for (int i = 0; i < 16; i++) sprintf(out + i * 2, "%02x", (h[i / 4] >> (8 * (i & 3))) & 0xff);
}

/* ---------- 网络小工具 ---------- */
static int mksock(const struct ep *e) {
	int fam = e->v6 ? AF_INET6 : AF_INET;
#ifdef __APPLE__
	int fd = socket(fam, SOCK_STREAM, 0), one = 1;
	if (fd < 0) return -1;
	fcntl(fd, F_SETFL, fcntl(fd, F_GETFL) | O_NONBLOCK);
	fcntl(fd, F_SETFD, FD_CLOEXEC);
	setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof one);
	unsigned idx = g_ifname ? if_nametoindex(g_ifname) : 0;
	if (g_ifname && (!idx || (e->v6 ? setsockopt(fd, IPPROTO_IPV6, IPV6_BOUND_IF, &idx, sizeof idx)
	                                 : setsockopt(fd, IPPROTO_IP, IP_BOUND_IF, &idx, sizeof idx)) < 0)) {
		close(fd);
		return -1;
	}
#else
	int fd = socket(fam, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0), one = 1;
	if (fd < 0) return -1;
	if (g_ifname && setsockopt(fd, SOL_SOCKET, SO_BINDTODEVICE, g_ifname, strlen(g_ifname) + 1) < 0) {
		close(fd);
		return -1;
	}
#endif
	setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
	struct sockaddr_storage ss;
	socklen_t sl;
	memset(&ss, 0, sizeof ss);
	if (e->v6) {
		struct sockaddr_in6 *a = (struct sockaddr_in6 *)&ss;
		a->sin6_family = AF_INET6, a->sin6_port = htons(e->port);
		memcpy(&a->sin6_addr, e->a, 16);
		sl = sizeof *a;
	} else {
		struct sockaddr_in *a = (struct sockaddr_in *)&ss;
		a->sin_family = AF_INET, a->sin_port = htons(e->port);
		memcpy(&a->sin_addr, e->a, 4);
		sl = sizeof *a;
	}
#ifdef __APPLE__
	ss.ss_len = sl;
#endif
	if (connect(fd, (struct sockaddr *)&ss, sl) < 0 && errno != EINPROGRESS) {
		close(fd);
		return -1;
	}
	return fd;
}

static int sock_err(int fd) {
	int e = 0;
	socklen_t l = sizeof e;
	return getsockopt(fd, SOL_SOCKET, SO_ERROR, &e, &l) ? errno : e;
}

static int connect_wait(const struct ep *e, int ms, double *rtt) {
	double t0 = now();
	int fd = mksock(e);
	if (fd < 0) return -1;
	struct pollfd p = {fd, POLLOUT, 0};
	if (poll(&p, 1, ms) != 1 || sock_err(fd)) {
		close(fd);
		return -1;
	}
	if (rtt) *rtt = (now() - t0) * 1000;
	return fd;
}

/* 发一个短请求、读到对端关闭，返回 body（已去掉首尾空白），失败返回 NULL */
static char *http_simple(const struct ep *e, const char *req, char *buf, int cap, int ms) {
	double dl = now() + ms / 1e3;
	int fd = connect_wait(e, ms, NULL), n = 0;
	if (fd < 0) return NULL;
	if (send(fd, req, strlen(req), MSG_NOSIGNAL) != (ssize_t)strlen(req)) goto fail;
	while (n < cap - 1) {
		int left = (int)((dl - now()) * 1000);
		struct pollfd p = {fd, POLLIN, 0};
		if (left <= 0 || poll(&p, 1, left) <= 0) break;
		int r = recv(fd, buf + n, cap - 1 - n, 0);
		if (r <= 0) break;
		n += r;
	}
	close(fd);
	buf[n] = 0;
	char *body = strstr(buf, "\r\n\r\n");
	if (!body || (strncmp(buf, "HTTP/1.1 200", 12) && strncmp(buf, "HTTP/1.0 200", 12))) return NULL;
	body += 4;
	if (strcasestr(buf, "transfer-encoding: chunked")) { /* 原地拼接所有 chunk */
		char *in = body, *out = body;
		for (;;) {
			char *nl = strstr(in, "\r\n");
			long sz = nl ? strtol(in, NULL, 16) : 0;
			if (sz <= 0 || nl + 2 + sz > buf + n) break;
			memmove(out, nl + 2, sz);
			out += sz, in = nl + 2 + sz + 2;
			if (in > buf + n) break;
		}
		*out = 0;
	}
	while (*body == ' ' || *body == '\r' || *body == '\n' || *body == '\t') body++;
	for (char *e = body + strlen(body); e > body && (e[-1] == ' ' || e[-1] == '\r' || e[-1] == '\n'); ) *--e = 0;
	return body;
fail:
	close(fd);
	return NULL;
}

/* 应用层往返延迟：同一条长连接上先发一个请求预热（经过代理时要等代理和节点建连），
 * 再计时 n 个请求从发出到收到第一个字节。代理 / VPN 会在本机伪造 TCP 握手，握手时间不可信。
 * 返回拿到的样本数（节点不支持长连接时为 0） */
static int http_rtt(const struct ep *e, double *out, int n) {
	char req[200], host[64], buf[8192];
	ep_host(e, host, sizeof host);
	int rl = snprintf(req, sizeof req, "GET / HTTP/1.1\r\nHost: %s\r\nUser-Agent: Mozilla/5.0\r\n\r\n", host);
	int fd = connect_wait(e, 1500, NULL), got = 0;
	if (fd < 0) return 0;
	for (int k = -1; k < n && !g_stop; k++) {
		double t0 = now(), tf = -1, dl = t0 + 2;
		long need = -1;
		int have = 0;
		if (send(fd, req, rl, MSG_NOSIGNAL) != rl) break;
		while (need < 0 || have < need) {
			int left = (int)((dl - now()) * 1000);
			struct pollfd p = {fd, POLLIN, 0};
			if (left <= 0 || poll(&p, 1, left) <= 0) goto out;
			int r = recv(fd, buf + have, sizeof buf - 1 - have, 0);
			if (r <= 0) goto out;
			if (tf < 0) tf = now();
			have += r;
			buf[have] = 0;
			if (need < 0) {
				char *h = strstr(buf, "\r\n\r\n"), *cl = strcasestr(buf, "content-length:");
				if (h && (!cl || cl > h)) goto out; /* 没有长度，没法在同一连接上继续 */
				if (h) need = (h + 4 - buf) + atol(cl + 15);
				if (need >= (long)sizeof buf) goto out;
			}
		}
		if (k >= 0) out[got++] = (tf - t0) * 1000;
	}
out:
	close(fd);
	return got;
}

/* ---------- 排队（dovalid）---------- */
static void make_imei(char out[16]) {
	static const char *TAC[] = {"86309606", "86107500", "86135803", "86330801", "86293103",
	                            "86824303", "86436303", "86970103", "86114003", "86663003"};
	sprintf(out, "%s%06d", TAC[rand() % 10], rand() % 1000000);
	int sum = 0;
	for (int i = 13, k = 0; i >= 0; i--, k++) {
		int d = out[i] - '0';
		if (k % 2 == 0 && (d *= 2) > 9) d -= 9;
		sum += d;
	}
	out[14] = '0' + (10 - sum % 10) % 10;
	out[15] = 0;
}

/* 0=拿到 key；1=节点拒绝（resp 是原始应答）；-1=网络失败 */
static int acquire(const struct ep *e, char *key, char *resp, int with_token) {
	char imei[16], h1[33], h2[33], tok[33] = "", s[160], req[700], buf[4096], host[64];
	ep_host(e, host, sizeof host);
	long ts = (long)time(NULL);
	make_imei(imei);
	if (with_token) {
		snprintf(s, sizeof s, "model=Android&imei=%s", imei);
		md5_hex(s, h1);
		snprintf(s, sizeof s, "stime=%ld&band=200&rand=12345555", ts);
		md5_hex(s, h2);
		snprintf(s, sizeof s, "%s%s", h1, h2);
		md5_hex(s, tok);
	}
	snprintf(req, sizeof req,
	         "GET /speed/dovalid?key=&flag=true&bandwidth=200&model=Android&imei=%s&time=%ld&app=globalspeed"
	         "&token=%s&pkg=com.cnspeedtest.globalspeed HTTP/1.1\r\nHost: %s\r\nUser-Agent: Mozilla/5.0\r\n"
	         "Connection: close\r\n\r\n",
	         imei, ts, tok, host);
	char *b = http_simple(e, req, buf, sizeof buf, 3500);
	if (!b) return -1;
	snprintf(resp, 40, "%s", b);
	if (b[0] != '1') return 1;
	b++;
	while (*b == '-' || *b == '|' || *b == ' ' || *b == ',') b++;
	int n = 0;
	while (n < 64 && ((b[n] >= '0' && b[n] <= '9') || ((b[n] | 32) >= 'a' && (b[n] | 32) <= 'z') || b[n] == '-' || b[n] == '_'))
		key[n] = b[n], n++;
	key[n] = 0;
	return n ? 0 : 1;
}

static void release(const struct ep *e, const char *key) {
	char req[256], buf[512], host[64];
	ep_host(e, host, sizeof host);
	snprintf(req, sizeof req, "POST /speed/dovalid?key=%s HTTP/1.1\r\nHost: %s\r\nContent-Length: 0\r\nConnection: close\r\n\r\n",
	         key, host);
	http_simple(e, req, buf, sizeof buf, 2000);
}

/* ---------- 多流测速 ---------- */
enum { S_CONN, S_REQ, S_HDR, S_DATA };
struct st { int fd, st, off, hl, fails; long long cur; char h[1024]; };

static long long unacked(int fd) {
	int q = 0;
#ifdef __APPLE__
	socklen_t l = sizeof q; /* 发送缓冲里还没被确认的字节 */
	return getsockopt(fd, SOL_SOCKET, SO_NWRITE, &q, &l) == 0 && q > 0 ? q : 0;
#else
	return ioctl(fd, SIOCOUTQ, &q) == 0 && q > 0 ? q : 0;
#endif
}

static long long conn_bytes(struct st *s, int up) {
	if (s->fd < 0) return 0;
	if (!up) return s->cur;
	long long v = s->st == S_DATA ? s->cur - unacked(s->fd) : 0;
	return v > 0 ? v : 0;
}

static void st_close(struct st *s, int up, long long *done) {
	*done += conn_bytes(s, up);
	if (s->fd >= 0 && up) { /* RST 关闭，丢掉发送缓冲里没发出去的数据，免得关闭后继续堵上行 */
		struct linger lg = {1, 0};
		setsockopt(s->fd, SOL_SOCKET, SO_LINGER, &lg, sizeof lg);
	}
	if (s->fd >= 0) close(s->fd);
	s->fd = -1;
	s->cur = 0;
}

/* JSON 字符串（内容都是程序自己的文字，只需转义引号、反斜杠和控制字符） */
static void jstr(const char *k, const char *v) {
	printf("\"%s\":\"", k);
	for (; *v; v++)
		if (*v == '"' || *v == '\\') printf("\\%c", *v);
		else if ((unsigned char)*v < 0x20) printf(" ");
		else putchar(*v);
	printf("\"");
}

static void note(const char *msg) {
	if (!g_json) { printf("%s\n", msg); return; }
	printf("{\"ev\":\"note\",");
	jstr("msg", msg);
	printf("}\n");
	fflush(stdout);
}

static void progress(const char *tag, double mbps) {
	if (g_json) {
		printf("{\"ev\":\"prog\",\"i\":%d,\"dir\":\"%s\",\"mbps\":%.2f}\n", g_slot, g_dirname, mbps);
		fflush(stdout);
	}
	if (g_tty) fprintf(stderr, "\r\033[K  %s %8.2f Mbps", tag, mbps);
}

/* 返回 Mbps，<0 表示一条流都没跑起来 */
static double phase(const struct ep *e, const char *key, int up, const char *label) {
	char req[1024], host[64];
	ep_host(e, host, sizeof host);
	if (!up)
		snprintf(req, sizeof req, "GET /speed/File(1G).dl?r=%ld&key=%s HTTP/1.1\r\nAccept: */*\r\nConnection: close\r\n"
		         "User-Agent: " UA_DOWN "\r\nHost:%s\r\n\r\n", (long)time(NULL), key, host);
	else
		snprintf(req, sizeof req, "POST /speed/doAnalsLoad.do HTTP/1.1\r\nConnection: close\r\nCache-Control: no-cache\r\n"
		         "Charset: UTF-8\r\nKey: %s\r\nContent-Type: multipart/form-data;boundary=" BOUNDARY "\r\n"
		         "User-Agent: " UA_UP "\r\nHost: %s\r\nAccept-Encoding: gzip\r\nContent-Length: %lld\r\n\r\n"
		         "--" BOUNDARY "\r\nContent-Disposition: form-data; name=\"upload\";filename=\"SPEED_%ld\"\r\n\r\n",
		         key, host, UP_CLEN, (long)time(NULL));
	int rlen = strlen(req);
	long long limit = UP_CLEN - (rlen - (int)(strstr(req, "\r\n\r\n") + 4 - req)) - 64;
	struct st s[MAXS];
	struct pollfd pf[MAXS];
	int n = g_streams, ever = 0;
	long long done = 0, bw = -1, last_b = 0;
	double t0 = now(), tw = t0 + g_warm, te = tw + g_secs, tw_real = 0, last_t = t0, shown = 0;
	for (int i = 0; i < n; i++) s[i] = (struct st){.fd = -1};
	for (;;) {
		double t = now();
		long long tot = done;
		for (int i = 0; i < n; i++) tot += conn_bytes(&s[i], up);
		if (bw < 0 && t >= tw) bw = tot, tw_real = t;
		if (t >= te || g_stop) {
			for (int i = 0; i < n; i++) st_close(&s[i], up, &done);
			if (!ever || bw < 0) return -1;
			return (done - bw) * 8 / (t - tw_real) / 1e6;
		}
		if (t - last_t >= 0.5) {
			shown = (tot - last_b) * 8 / (t - last_t) / 1e6;
			last_b = tot, last_t = t;
			if (bw >= 0) progress(label, shown); /* 预热期的数字（缓冲灌满前）不显示 */
		}
		int np = 0;
		for (int i = 0; i < n; i++) {
			if (s[i].fd < 0 && s[i].fails < 5) {
				s[i].fd = mksock(e);
				s[i].st = S_CONN, s[i].off = s[i].hl = 0, s[i].cur = 0;
				if (s[i].fd < 0) s[i].fails++;
			}
			pf[i].fd = s[i].fd;
			pf[i].revents = 0;
			pf[i].events = s[i].st == S_CONN || s[i].st == S_REQ ? POLLOUT
			             : s[i].st == S_DATA && up ? POLLOUT | POLLIN : POLLIN;
			np++;
		}
		int wait = (int)(((bw < 0 ? tw : te) - t) * 1000) + 1;
		if (wait > 100) wait = 100;
		if (poll(pf, np, wait) <= 0) continue;
		for (int i = 0; i < n; i++) {
			struct st *c = &s[i];
			short ev = pf[i].revents;
			if (c->fd < 0 || !ev) continue;
			if (c->st == S_CONN) {
				if (sock_err(c->fd)) { c->fails++; st_close(c, up, &done); continue; }
				c->st = S_REQ;
			}
			if (c->st == S_REQ) {
				ssize_t r = send(c->fd, req + c->off, rlen - c->off, MSG_NOSIGNAL);
				if (r < 0 && errno != EAGAIN) { c->fails++; st_close(c, up, &done); continue; }
				if (r > 0 && (c->off += r) == rlen) c->st = up ? S_DATA : S_HDR;
				if (up && c->st == S_DATA) ever = 1;
				continue;
			}
			if (c->st == S_HDR) {
				ssize_t r = recv(c->fd, c->h + c->hl, sizeof c->h - 1 - c->hl, 0);
				if (r <= 0) { if (r == 0 || errno != EAGAIN) { c->fails++; st_close(c, up, &done); } continue; }
				c->hl += r;
				c->h[c->hl] = 0;
				char *e = strstr(c->h, "\r\n\r\n");
				if (!e) { if (c->hl >= (int)sizeof c->h - 1) { c->fails = 9; st_close(c, up, &done); } continue; }
				if (strncmp(c->h + 8, " 200", 4)) { c->fails = 9; st_close(c, up, &done); continue; }
				c->cur = c->hl - (e + 4 - c->h);
				c->st = S_DATA;
				ever = 1;
				continue;
			}
			if (!up) {
				for (int k = 0; k < 8; k++) {
					ssize_t r = recv(c->fd, g_junk, sizeof g_junk, MSG_TRUNC | MSG_DONTWAIT);
					if (r > 0) { c->cur += r; continue; }
					if (r == 0 || errno != EAGAIN) st_close(c, up, &done); /* 断了就重连，计数保留 */
					break;
				}
			} else {
				if (ev & (POLLIN | POLLERR | POLLHUP)) { st_close(c, up, &done); continue; } /* 服务器提前应答/断开 */
				ssize_t r = send(c->fd, g_chunk, sizeof g_chunk, MSG_NOSIGNAL | MSG_DONTWAIT);
				if (r > 0) c->cur += r;
				else if (errno != EAGAIN) st_close(c, up, &done);
				if (c->fd >= 0 && c->cur >= limit) st_close(c, up, &done);
			}
		}
	}
}

/* ---------- 节点选择与输出 ---------- */
static const char *loc_id(int idx) {
	const char *p = LOC_IDS;
	while (idx--) p += strlen(p) + 1;
	return p;
}

static int loc_first_node(int idx) {
	int k = 0;
	for (int i = 0; i < idx; i++) k += LOC_N[i];
	return k;
}

static int id_match(const char *id, const char *tok, size_t tl) {
	size_t il = strlen(id);
	if (il == tl && !memcmp(id, tok, tl)) return 1;
	if (il > tl && id[tl] == '-' && !memcmp(id, tok, tl)) return 1;               /* jiangsu → jiangsu-* */
	if (il > tl && id[il - tl - 1] == '-' && !memcmp(id + il - tl, tok, tl)) return 1; /* nanjing → *-nanjing */
	return 0;
}

static void print_row(const char *place, int op, double rtt, double dn, double upv, const char *err) {
	if (g_tty) fprintf(stderr, "\r\033[K");
	if (g_json) {
		printf("{\"ev\":\"row\",\"i\":%d,", g_slot);
		jstr("place", place);
		printf(",");
		jstr("op", op >= 0 ? OPNAME[op] : "");
		printf(",\"rtt\":%.1f,\"down\":%.2f,\"up\":%.2f", err ? -1 : rtt, err ? -1 : dn, err ? -1 : upv);
		if (g_single && !err) printf(",\"down1\":%.2f,\"up1\":%.2f", g_s1d, g_s1u);
		if (err) printf(","), jstr("err", err);
		printf("}\n");
		fflush(stdout);
		return;
	}
	int w = 0;
	for (const unsigned char *c = (const unsigned char *)place; *c; c++)
		if ((*c & 0xc0) != 0x80) w += *c >= 0xe0 ? 2 : 1;
	printf("%s%*s %s  ", place, w < 22 ? 22 - w : 0, "", op >= 0 ? OPNAME[op] : "----");
	if (err) { printf("   %s\n", err); fflush(stdout); return; }
	printf(rtt >= 0 ? " %7.1f ms" : "          -", rtt);
	if (g_dir & 1) printf(dn >= 0 ? " %10.2f" : "        失败", dn);
	if (g_dir & 2) printf(upv >= 0 ? " %10.2f" : "        失败", upv);
	if (g_single && (g_dir & 1)) printf(g_s1d >= 0 ? " %10.2f" : "        失败", g_s1d);
	if (g_single && (g_dir & 2)) printf(g_s1u >= 0 ? " %10.2f" : "        失败", g_s1u);
	printf("\n");
	fflush(stdout);
}

static void print_header(void) {
	if (g_json) { printf("{\"ev\":\"start\",\"dir\":%d,\"v6\":%d}\n", g_dir, g_v6); fflush(stdout); return; }
	printf("节点%19s运营商       延迟", "");
	if (g_dir & 1) printf("  下行 Mbps");
	if (g_dir & 2) printf("  上行 Mbps");
	if (g_single && (g_dir & 1)) printf("  单线下行");
	if (g_single && (g_dir & 2)) printf("  单线上行");
	printf("\n");
	fflush(stdout);
}

static struct ep g_held;
static char g_held_key[72];

static void phase_done(const char *dir, double mbps) {
	if (!g_json || g_stop) return;
	printf("{\"ev\":\"phase\",\"i\":%d,\"dir\":\"%s\",\"mbps\":%.2f}\n", g_slot, dir, mbps);
	fflush(stdout);
}

static void test_slot(const char *const *places, int op, const struct ep *cand, int nc) {
	char key[72], resp[48] = "", last[96] = "连不上";
	g_slot++;
	if (g_json) {
		printf("{\"ev\":\"slot\",\"i\":%d,", g_slot);
		jstr("place", places[0]);
		printf(",");
		jstr("op", op >= 0 ? OPNAME[op] : "");
		printf("}\n");
		fflush(stdout);
	}
	for (int i = 0; i < nc && i < MAXCAND && !g_stop; i++) {
		const struct ep *e = &cand[i];
		const char *place = places[i];
		double rtt = 0, v[5], h[5];
		int ok = 0, nh = http_rtt(e, h, 5); /* 优先用应用层往返（代理下握手是本机伪造的） */
		for (int k = 0; k < 5; k++) {
			if (nh) {
				if (k >= nh) break;
				rtt = h[k];
			} else { /* 节点不支持长连接：退回 TCP 握手时间 */
				int fd = connect_wait(e, 1500, &rtt);
				if (fd < 0) continue;
				close(fd);
			}
			int j = ok++;
			for (; j > 0 && v[j - 1] > rtt; j--) v[j] = v[j - 1];
			v[j] = rtt;
		}
		if (!ok) continue;
		double med = ok & 1 ? v[ok / 2] : (v[ok / 2 - 1] + v[ok / 2]) / 2;
		int r = acquire(e, key, resp, 1);
		if (r != 0) r = acquire(e, key, resp, 0); /* 带 token 被拒时试一次空 token */
		if (r != 0) {
			snprintf(last, sizeof last, r < 0 ? "排队请求失败" : "节点拒绝: %.30s", resp);
			continue;
		}
		g_held = *e;
		snprintf(g_held_key, sizeof g_held_key, "%s", key);
		if (g_json) { /* 拿到排队名额：告诉界面实际用的节点和延迟 */
			printf("{\"ev\":\"node\",\"i\":%d,", g_slot);
			jstr("place", place);
			printf(",\"rtt\":%.1f}\n", med);
			fflush(stdout);
		}
		char tag[64];
		double dn = -1, up = -1;
		const char *on = op >= 0 ? OPNAME[op] : "";
		g_s1d = g_s1u = -1;
		if (g_dir & 1) { snprintf(tag, sizeof tag, "%s %s 下行", place, on); g_dirname = "down"; dn = phase(e, key, 0, tag); phase_done("down", dn); }
		if ((g_dir & 2) && !g_stop) { snprintf(tag, sizeof tag, "%s %s 上行", place, on); g_dirname = "up"; up = phase(e, key, 1, tag); phase_done("up", up); }
		if (g_single) { /* 单线程对照：同一个排队名额，1 条连接 */
			int keep = g_streams;
			g_streams = 1;
			if ((g_dir & 1) && !g_stop) { snprintf(tag, sizeof tag, "%s %s 单线下行", place, on); g_dirname = "down1"; g_s1d = phase(e, key, 0, tag); phase_done("down1", g_s1d); }
			if ((g_dir & 2) && !g_stop) { snprintf(tag, sizeof tag, "%s %s 单线上行", place, on); g_dirname = "up1"; g_s1u = phase(e, key, 1, tag); phase_done("up1", g_s1u); }
			g_streams = keep;
		}
		release(e, key);
		g_held_key[0] = 0;
		if (g_stop) return;
		print_row(place, op, med, dn, up, NULL);
		return;
	}
	if (!g_stop) print_row(places[0], op, -1, -1, -1, last);
}

#define NNODE ((int)(sizeof NODES / sizeof NODES[0]))
static short g_node_loc[NNODE];

/* 并发探测：握手后发一个 HTTP 请求，收到回应的首字节才算通，rtt 取发请求到首字节的时间。
 * 只看握手的话，代理 / VPN 下所有节点都是本机伪造的 ~1 ms，死节点也会被当成能连。
 * rtt[i] 取本轮与已有值中较小者（初值 <0 表示未测通） */
static void probe(const struct ep *nds, int n, double *rtt, int ms) {
	enum { BATCH = 128 };
	for (int b = 0; b < n && !g_stop; b += BATCH) {
		int m = n - b < BATCH ? n - b : BATCH, left = m;
		struct pollfd pf[BATCH];
		double ts[BATCH];
		for (int i = 0; i < m; i++) {
			pf[i].fd = mksock(&nds[b + i]);
			pf[i].events = POLLOUT;
			ts[i] = -1;
			if (pf[i].fd < 0) left--;
		}
		double dl = now() + ms / 1e3;
		while (left > 0 && !g_stop) {
			int w = (int)((dl - now()) * 1000);
			if (w <= 0 || poll(pf, m, w) <= 0) break;
			for (int i = 0; i < m; i++) {
				if (pf[i].fd < 0 || !pf[i].revents) continue;
				if (ts[i] < 0) { /* 刚连上：发请求，改等回应 */
					char req[200], host[64];
					ep_host(&nds[b + i], host, sizeof host);
					int rl = snprintf(req, sizeof req, "GET / HTTP/1.1\r\nHost: %s\r\nConnection: close\r\n\r\n", host);
					if (!sock_err(pf[i].fd) && send(pf[i].fd, req, rl, MSG_NOSIGNAL) == rl) {
						ts[i] = now();
						pf[i].events = POLLIN;
						continue;
					}
				} else {
					char c;
					if (recv(pf[i].fd, &c, 1, 0) == 1) {
						double v = (now() - ts[i]) * 1000, *r = &rtt[b + i];
						if (*r < 0 || v < *r) *r = v;
					}
				}
				close(pf[i].fd);
				pf[i].fd = -1;
				left--;
			}
		}
		for (int i = 0; i < m; i++) if (pf[i].fd >= 0) close(pf[i].fd);
	}
}

/* 有序插入，保留 val 最小的 k 个 */
static void topk(int *id, double *val, int *n, int k, int nid, double v) {
	int j = *n;
	if (j == k) {
		if (val[k - 1] <= v) return;
		j = k - 1;
	} else
		(*n)++;
	for (; j > 0 && val[j - 1] > v; j--) id[j] = id[j - 1], val[j] = val[j - 1];
	id[j] = nid, val[j] = v;
}

/* ---------- 本机出口识别（全球网测控制服务器，明文 HTTP）---------- */
static const char *PROV[][2] = {
	{"北京", "beijing"}, {"天津", "tianjin"}, {"上海", "shanghai"}, {"重庆", "chongqing"}, {"河北", "hebei"},
	{"山西", "shanxi"}, {"内蒙古", "inner"}, {"辽宁", "liaoning"}, {"吉林", "jilin"}, {"黑龙江", "heilongjiang"},
	{"江苏", "jiangsu"}, {"浙江", "zhejiang"}, {"安徽", "anhui"}, {"福建", "fujian"}, {"江西", "jiangxi"},
	{"山东", "shandong"}, {"河南", "henan"}, {"湖北", "hubei"}, {"湖南", "hunan"}, {"广东", "guangdong"},
	{"广西", "guangxi"}, {"海南", "hainan"}, {"四川", "sichuan"}, {"贵州", "guizhou"}, {"云南", "yunnan"},
	{"西藏", "tibet"}, {"陕西", "shaanxi"}, {"甘肃", "gansu"}, {"青海", "qinghai"}, {"宁夏", "ningxia"},
	{"新疆", "xinjiang"}};
static const char *OPCN[] = {"电信", "联通", "移动", "教育网", "广电"};

/* 极简 DNS：只查 A 记录。先用 /etc/resolv.conf 里的（OpenWrt 上是本机 dnsmasq），再试阿里/腾讯 */
static uint32_t resolve(const char *host) {
	uint32_t ns[4];
	int nn = 0;
	char rc[2048], a[64];
	int fd0 = open("/etc/resolv.conf", O_RDONLY | O_CLOEXEC), rl = fd0 < 0 ? 0 : read(fd0, rc, sizeof rc - 1);
	if (fd0 >= 0) close(fd0);
	rc[rl > 0 ? rl : 0] = 0;
	struct in_addr x;
	for (char *p = rc; nn < 2 && (p = strstr(p, "nameserver")); p += 10)
		if (p == rc || p[-1] == '\n') {
			char *v = p + 10;
			int l = 0;
			while (*v == ' ' || *v == '\t') v++;
			while (l < 63 && v[l] && v[l] != '\n' && v[l] != ' ' && v[l] != '\t' && v[l] != '\r') a[l] = v[l], l++;
			a[l] = 0;
			if (inet_aton(a, &x)) ns[nn++] = x.s_addr;
		}
	ns[nn++] = htonl(0xdf050505); /* 223.5.5.5 */
	ns[nn++] = htonl(0x771d1d1d); /* 119.29.29.29 */
	unsigned char q[300], r[1500];
	int id = rand() & 0xffff, ql = 12;
	memset(q, 0, 12);
	q[0] = id >> 8, q[1] = id, q[2] = 1, q[5] = 1;
	for (const char *p = host; *p; ) {
		size_t l = strcspn(p, ".");
		if (!l || l > 63 || ql + l + 6 > sizeof q) return 0;
		q[ql++] = l;
		memcpy(q + ql, p, l);
		ql += l, p += l + (p[l] == '.');
	}
	q[ql++] = 0, q[ql++] = 0, q[ql++] = 1, q[ql++] = 0, q[ql++] = 1;
	for (int i = 0; i < nn; i++) {
		int fd = socket(AF_INET, SOCK_DGRAM, 0);
		struct sockaddr_in sa = {.sin_family = AF_INET, .sin_port = htons(53), .sin_addr.s_addr = ns[i]};
		struct pollfd pf = {fd, POLLIN, 0};
		int n = -1;
		if (fd >= 0 && sendto(fd, q, ql, 0, (struct sockaddr *)&sa, sizeof sa) == ql && poll(&pf, 1, 1500) == 1)
			n = recv(fd, r, sizeof r, 0);
		if (fd >= 0) close(fd);
		if (n < 12 || r[0] != q[0] || r[1] != q[1] || (r[3] & 15)) continue;
		int an = r[6] << 8 | r[7], off = ql; /* 跳过回显的问题段 */
		while (an-- > 0 && off < n) {
			while (off < n && r[off] && (r[off] & 0xc0) != 0xc0) off += r[off] + 1;
			off += off < n && r[off] ? 2 : 1;
			if (off + 10 > n) break;
			int type = r[off] << 8 | r[off + 1], len = r[off + 8] << 8 | r[off + 9];
			off += 10;
			if (type == 1 && len == 4 && off + 4 <= n)
				return (uint32_t)r[off] << 24 | r[off + 1] << 16 | r[off + 2] << 8 | r[off + 3];
			off += len;
		}
	}
	return 0;
}

static const char *CTRL[][2] = {{"dlc.duoweisoft.com", "8096"}, {"dlcv2.duoweisoft.com", "8088"}};
static uint32_t g_ctrl_ip;
static int g_ctrl;
static char g_myip[48], g_prov_cn[32], g_city_cn[32];

/* 成功返回 0：op = 运营商编号（未知为 -1），prov = 省份 id 前缀（未知为 NULL），info = 显示用文字 */
static int detect(int *op, const char **prov, char *info, int cap) {
	char req[256], buf[2048];
	for (int c = 0; c < 2; c++) {
		uint32_t ip = resolve(CTRL[c][0]);
		if (!ip) continue;
		snprintf(req, sizeof req, "GET /dataServer/getIpLocSP.php HTTP/1.1\r\nHost: %s:%s\r\n"
		         "User-Agent: Dalvik/2.1.0 (Linux; U; Android 14)\r\nConnection: close\r\n\r\n", CTRL[c][0], CTRL[c][1]);
		struct ep ce = ep4(ip, atoi(CTRL[c][1]), 0);
		char *b = http_simple(&ce, req, buf, sizeof buf, 4000);
		if (!b || !strchr(b, '|')) continue;
		/* 203.0.113.10|["中国","广东","珠海","","联通"]|2|联通|2654 */
		char *f[6] = {0}, *q = strchr(b, '[');
		int nf = 0;
		*strchr(b, '|') = 0;
		while (q && nf < 6 && (q = strchr(q, '"'))) {
			char *e = strchr(q + 1, '"');
			if (!e) break;
			*e = 0;
			f[nf++] = q + 1;
			q = e + 1;
		}
		*op = -1, *prov = NULL;
		for (int i = 0; f[4] && i < 5; i++) if (!strcmp(f[4], OPCN[i])) *op = i;
		for (int i = 0; f[1] && i < (int)(sizeof PROV / sizeof PROV[0]); i++) if (!strcmp(f[1], PROV[i][0])) *prov = PROV[i][1];
		snprintf(info, cap, "%s  %s %s %s", b, f[1] ? f[1] : "", f[2] ? f[2] : "", f[4] ? f[4] : "");
		snprintf(g_myip, sizeof g_myip, "%s", b);
		snprintf(g_prov_cn, sizeof g_prov_cn, "%s", f[1] ? f[1] : "");
		snprintf(g_city_cn, sizeof g_city_cn, "%s", f[2] ? f[2] : "");
		g_ctrl_ip = ip, g_ctrl = c;
		return 0;
	}
	return -1;
}

static int in_prov(const char *id, const char *prov) {
	size_t l = strlen(prov);
	return !strncmp(id, prov, l) && (id[l] == '-' || !id[l]);
}

static void urlenc(char *o, size_t cap, const char *s) {
	size_t n = 0;
	for (const unsigned char *c = (const unsigned char *)s; *c && n + 4 < cap; c++) {
		if ((*c >= '0' && *c <= '9') || ((*c | 32) >= 'a' && (*c | 32) <= 'z') || *c == '-' || *c == '_' || *c == '.')
			o[n++] = *c;
		else
			n += sprintf(o + n, "%%%02X", *c);
	}
	o[n] = 0;
}

/* 在 [p, end) 里取 "key":"值" 或 "key":数字 */
static int jfield(const char *p, const char *end, const char *key, char *out, int cap) {
	char k[24];
	snprintf(k, sizeof k, "\"%s\":", key);
	const char *f = strstr(p, k);
	if (!f || f >= end) return 0;
	f += strlen(k);
	if (*f == '"') f++;
	int n = 0;
	while (f < end && *f != '"' && *f != ',' && *f != '}' && n < cap - 1) out[n++] = *f++;
	out[n] = 0;
	return n;
}

/* ---------- 官方推荐 + 缓存 ----------
 * 控制服务器按 IP 限频（一个 IP 短时间请求十来次就会被暂时拒绝），所以识别结果和三网推荐列表
 * 缓存在 /tmp/taier.cache，CACHE_TTL 内不再请求；每次运行仍会现场握手挑能连上的节点。 */
#define CACHE_PATH "/tmp/taier.cache" /* IPv6 用 /tmp/taier6.cache */
#define CACHE_TTL (3 * 86400)
#define MAXL 16
static const char *g_cache = CACHE_PATH;
struct olist { int n; struct ep nd[MAXL]; char name[MAXL][40]; };
static struct olist g_ol[5];
static int g_myop = -1;

/* 官方推荐（mobilematch_many.php）：按运营商返回列表，本市排第一。返回条数，-1 = 请求失败 */
static int fetch_official(int op, struct olist *L) {
	char pv[100], ct[100], on[40], req[700], buf[8192];
	urlenc(pv, sizeof pv, g_prov_cn), urlenc(ct, sizeof ct, g_city_cn), urlenc(on, sizeof on, OPCN[op]);
	for (int t = 0; t < 2; t++) {
		int c = (g_ctrl + t) % 2;
		uint32_t ip = t == 0 && g_ctrl_ip ? g_ctrl_ip : resolve(CTRL[c][0]); /* 走缓存时没识别过，两台都要解析 */
		if (!ip) continue;
		snprintf(req, sizeof req,
		         "GET /dataServer/mobilematch_many.php?ip=%s&network=4&province=%s&city=%s&wifioper=%s&mobileoperid="
		         "&ipv6=%d&model=Android&pkg=com.cnspeedtest.globalspeed HTTP/1.1\r\nHost: %s:%s\r\n"
		         "User-Agent: Dalvik/2.1.0 (Linux; U; Android 14)\r\nConnection: close\r\n\r\n",
		         g_myip, pv, ct, on, g_v6, CTRL[c][0], CTRL[c][1]);
		struct ep ce = ep4(ip, atoi(CTRL[c][1]), 0);
		char *b = http_simple(&ce, req, buf, sizeof buf, 5000);
		if (!b || *b != '[') continue;
		L->n = 0;
		for (char *o = strchr(b, '{'); o && L->n < MAXL; o = strchr(o + 1, '{')) {
			char *e = strchr(o, '}'), hip[64], port[12], host[48];
			struct ep nd;
			if (!e) break;
			if (!jfield(o, e, "hostip", hip, sizeof hip) || !jfield(o, e, "hostname", host, sizeof host) ||
			    !strstr(host, OPCN[op]))
				continue;
			int pt = jfield(o, e, "port", port, sizeof port) ? atoi(port) : 65499;
			if (pt <= 0 || pt > 65535 || !ep_parse(hip, pt, op, &nd) || nd.v6 != g_v6) continue;
			L->nd[L->n] = nd;
			if (!jfield(o, e, "city", L->name[L->n], 40)) snprintf(L->name[L->n], 40, "%s", host);
			L->n++;
		}
		return L->n;
	}
	return -1;
}

/* 缓存格式：第一行 "taier2 <时间> <运营商> <出口IP> <省> <市>"，之后每行 "<运营商> <ip> <端口> <名字>"；
 * 运营商的列表为空时写一行 "<运营商> -" */
static int cache_load(void) {
	static char b[16384];
	int fd = open(g_cache, O_RDONLY | O_CLOEXEC), n = fd < 0 ? 0 : read(fd, b, sizeof b - 1);
	if (fd >= 0) close(fd);
	if (n <= 0) return -1;
	b[n] = 0;
	char *line = b, *nl;
	long ts;
	int op, got = 0;
	if (strncmp(b, "taier2 ", 7)) return -1;
	ts = strtol(b + 7, &line, 10);
	if (time(NULL) - ts > CACHE_TTL || time(NULL) < ts) return -1;
	op = strtol(line, &line, 10);
	char *f[3] = {0};
	for (int i = 0; i < 3; i++) {
		while (*line == ' ') line++;
		f[i] = line;
		while (*line && *line != ' ' && *line != '\n') line++;
		if (*line) *line++ = 0;
	}
	if (!*f[0] || !*f[1] || !*f[2]) return -1;
	snprintf(g_myip, sizeof g_myip, "%s", f[0]);
	snprintf(g_prov_cn, sizeof g_prov_cn, "%s", f[1]);
	snprintf(g_city_cn, sizeof g_city_cn, "%s", f[2]);
	g_myop = op;
	for (int i = 0; i < 5; i++) g_ol[i].n = -1;
	for (; *line; line = nl) {
		nl = strchr(line, '\n');
		nl = nl ? (*nl = 0, nl + 1) : line + strlen(line);
		char *p = line;
		int o = strtol(p, &p, 10);
		if (o < 0 || o > 4 || p == line) continue;
		if (g_ol[o].n < 0) g_ol[o].n = 0, got++;
		while (*p == ' ') p++;
		if (*p == '-') continue;
		char *ipstr = p;
		while (*p && *p != ' ') p++;
		if (!*p) continue;
		*p++ = 0;
		struct ep nd;
		int pt = strtol(p, &p, 10);
		while (*p == ' ') p++;
		if (pt <= 0 || pt > 65535 || !ep_parse(ipstr, pt, o, &nd) || nd.v6 != g_v6 || g_ol[o].n >= MAXL) continue;
		struct olist *L = &g_ol[o];
		L->nd[L->n] = nd;
		snprintf(L->name[L->n], 40, "%s", p);
		L->n++;
	}
	return got ? 0 : -1;
}

static void cache_save(void) {
	char tmp[64], a[48];
	snprintf(tmp, sizeof tmp, "%s.tmp", g_cache);
	int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
	if (fd < 0) return;
	dprintf(fd, "taier2 %ld %d %s %s %s\n", (long)time(NULL), g_myop, *g_myip ? g_myip : "-",
	        *g_prov_cn ? g_prov_cn : "-", *g_city_cn ? g_city_cn : "-");
	for (int o = 0; o < 5; o++) {
		if (g_ol[o].n < 0) continue;
		if (!g_ol[o].n) dprintf(fd, "%d -\n", o);
		for (int i = 0; i < g_ol[o].n; i++)
			dprintf(fd, "%d %s %d %s\n", o, ep_addr(&g_ol[o].nd[i], a, sizeof a), g_ol[o].nd[i].port, g_ol[o].name[i]);
	}
	close(fd);
	rename(tmp, g_cache);
}

/* 从推荐列表里按顺序取前 MAXCAND 个握手能通的（例如广东移动的 9443 端口节点只有移动网内能连） */
static int pick_official(const struct olist *L, struct ep *cand, char names[][40]) {
	double rtt[MAXL];
	int nc = 0;
	if (L->n <= 0) return 0;
	for (int i = 0; i < L->n; i++) rtt[i] = -1;
	probe(L->nd, L->n, rtt, 1500);
	for (int i = 0; i < L->n && nc < MAXCAND; i++)
		if (rtt[i] >= 0) cand[nc] = L->nd[i], memcpy(names[nc], L->name[i], 40), nc++;
	return nc;
}

/* 自动选点：本机运营商排第一。按官方推荐列表（本市优先）选；
 * 拿不到的运营商（或用了 -c）改用内置节点：优先本省，并发握手探测，前 5 名复测 3 轮取最小值 */
static void run_auto(const short *sel, int ns, int *oporder, int nop, int whole, int refresh, int ops_given) {
	enum { NPOOL = NNODE > NNODE6 ? NNODE : NNODE6 };
	static int top[6 * 5];
	static double rt[NPOOL], rt2[6 * 5];
	static struct ep cands[6][MAXCAND], pool[NPOOL], tops[6 * 5];
	static const char *pname[NPOOL];
	static char names[6][MAXCAND][40];
	char failpath[64];
	snprintf(failpath, sizeof failpath, "%s.fail", g_cache);
	int ncand[6] = {0}, ok = 0;
	const char *prov = NULL;
	char info[160] = "", miss[64] = "";
	for (int i = 0; i < 5; i++) g_ol[i].n = -1;
	int hit = whole && !refresh && cache_load() == 0;
	if (!hit && whole && !refresh && g_v6) { /* v6 还没有缓存：线路识别和 IP 版本无关，借用 v4 缓存里的结果 */
		g_cache = CACHE_PATH;
		hit = cache_load() == 0;
		g_cache = "/tmp/taier6.cache";
		for (int i = 0; i < 5; i++) g_ol[i].n = -1; /* 推荐列表要按 v6 重新拉 */
	}
	if (hit) {
		ok = 1;
		snprintf(info, sizeof info, "%s %s %s", g_prov_cn, g_city_cn, g_myop >= 0 && g_myop < 5 ? OPCN[g_myop] : "");
	} else {
		struct stat st;
		int cool = !refresh && stat(failpath, &st) == 0 && time(NULL) - st.st_mtime < 1800;
		if (g_tty && !cool) fprintf(stderr, "  识别本机线路…");
		ok = !cool && detect(&g_myop, &prov, info, sizeof info) == 0;
		if (g_tty) fprintf(stderr, "\r\033[K");
		if (ok) unlink(failpath);
		else if (!cool && whole) close(open(failpath, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644));
		if (cool) snprintf(info, sizeof info, "cool");
	}
	for (int i = 0; ok && !prov && i < (int)(sizeof PROV / sizeof PROV[0]); i++)
		if (!strcmp(g_prov_cn, PROV[i][0])) prov = PROV[i][1];
	if (ok && g_json) {
		printf("{\"ev\":\"me\",");
		jstr("ip", g_myip), printf(","), jstr("prov", g_prov_cn), printf(","), jstr("city", g_city_cn), printf(",");
		jstr("op", g_myop >= 0 && g_myop < 5 ? OPCN[g_myop] : "");
		printf(",\"v6\":%d}\n", g_v6);
		fflush(stdout);
	} else if (ok) printf("本机 %s\n", info);
	else if (!strcmp(info, "cool")) note("本机线路识别 30 分钟内失败过，不知道自己的运营商，三网都测（-r 强制重试识别）");
	else note("本机线路识别失败，不知道自己的运营商，三网都按内置节点就近测");
	if (!ops_given && ok && g_myop >= 0 && g_myop <= 4) oporder[0] = g_myop, nop = 1; /* 没给 -o 就只测本机运营商 */
	for (int i = 1; i < nop; i++) /* 本机运营商提到最前 */
		if (oporder[i] == g_myop) { memmove(oporder + 1, oporder, i * sizeof *oporder); oporder[0] = g_myop; }
	int dirty = 0;
	for (int oi = 0; oi < nop && ok && whole && !g_stop; oi++) {
		int o = oporder[oi];
		if (o > 4) continue;
		if (g_ol[o].n < 0) { /* 缓存里没有这个运营商（例如之前只测过本机的）就补拉一次 */
			if (g_tty) fprintf(stderr, "\r\033[K  获取%s推荐节点…", OPNAME[o]);
			if (fetch_official(o, &g_ol[o]) >= 0) dirty = 1;
		}
		if (g_tty) fprintf(stderr, "\r\033[K  挑选%s节点…", OPNAME[o]);
		ncand[oi] = pick_official(&g_ol[o], cands[oi], names[oi]);
		if (!ncand[oi] && strlen(miss) + 8 < sizeof miss) strcat(strcat(miss, *miss ? "、" : ""), OPNAME[o]);
	}
	if (dirty) cache_save();
	if (g_tty) fprintf(stderr, "\r\033[K");
	if (*miss) {
		char m[160];
		snprintf(m, sizeof m, "%s的官方推荐节点拿不到或都连不上，改用内置节点就近选", miss);
		note(m);
	}
	for (int round = 0; round < 2 && !g_stop; round++) { /* 第二轮：本省节点都连不上的运营商，扩到全国就近选 */
	int np = 0, nt = 0, need = 0;
	for (int oi = 0; oi < nop; oi++) need |= !ncand[oi];
	if (!need) break;
	for (int oi = 0; oi < nop; oi++) {
		if (ncand[oi]) continue;
		int o = oporder[oi], local = 0;
		for (int pass = round; pass < 2 && !local; pass++) {
			if (g_v6) { /* v6 内置表按中文省名匹配本省 */
				if (pass == 0 && !*g_prov_cn) continue;
				for (int k = 0; k < NNODE6 && np < NPOOL; k++) {
					if (NODES6[k].op != o || (pass == 0 && strcmp(NODES6[k].prov, g_prov_cn))) continue;
					struct ep e = {{0}, NODES6[k].port, (uint8_t)o, 1};
					memcpy(e.a, NODES6[k].a, 16);
					pool[np] = e, pname[np++] = NODES6[k].city, local = 1;
				}
				continue;
			}
			if (pass == 0 && (!prov || !whole)) continue; /* 用户给了 -c 就不再按省收窄 */
			for (int si = 0; si < ns; si++) {
				const char *id = loc_id(sel[si]);
				if (whole && (!strncmp(id, "asia", 4) || !strncmp(id, "europe", 6))) continue;
				if (pass == 0 && !in_prov(id, prov)) continue;
				for (int k = 0; k < NNODE && np < NPOOL; k++)
					if (g_node_loc[k] == sel[si] && NODES[k].op == o)
						pool[np] = ep4(NODES[k].ip, NODES[k].port, o), pname[np++] = id, local = 1;
			}
		}
	}
	if (np) {
		if (g_tty) fprintf(stderr, "  探测 %d 个节点…", np);
		for (int i = 0; i < np; i++) rt[i] = -1;
		probe(pool, np, rt, 1000);
		for (int oi = 0; oi < nop; oi++) {
			int id[5], n = 0;
			double v[5];
			for (int i = 0; i < np; i++)
				if (pool[i].op == oporder[oi] && rt[i] >= 0) topk(id, v, &n, 5, i, rt[i]);
			for (int i = 0; i < n; i++) top[nt++] = id[i];
		}
		for (int i = 0; i < nt; i++) rt2[i] = -1, tops[i] = pool[top[i]];
		for (int r = 0; r < 3 && !g_stop; r++) probe(tops, nt, rt2, 1000);
		if (g_tty) fprintf(stderr, "\r\033[K");
		for (int oi = 0; oi < nop; oi++) {
			if (ncand[oi]) continue;
			int id[MAXCAND];
			double v[MAXCAND];
			for (int i = 0; i < nt; i++)
				if (tops[i].op == oporder[oi] && rt2[i] >= 0) topk(id, v, &ncand[oi], MAXCAND, top[i], rt2[i]);
			for (int i = 0; i < ncand[oi]; i++)
				cands[oi][i] = pool[id[i]], snprintf(names[oi][i], 40, "%s", pname[id[i]]);
		}
	}
	}
	print_header();
	for (int oi = 0; oi < nop && !g_stop; oi++) {
		const char *places[MAXCAND];
		for (int i = 0; i < MAXCAND; i++) places[i] = names[oi][i];
		if (ncand[oi]) test_slot(places, oporder[oi], cands[oi], ncand[oi]);
		else print_row("-", oporder[oi], -1, -1, -1, "没有可达节点");
	}
}

static void on_sig(int s) { (void)s; g_stop = 1; }

static void usage(void) {
	printf("taier " VERSION " — 全球网测三网节点测速\n"
	       "用法: taier [选项]\n"
	       "  默认：识别本机线路，只测本机运营商，按全球网测官方推荐（本市优先）选节点\n"
	       "  -c 城市   只测这些城市：-l 里的 id、省份前缀(jiangsu)、城市名(nanjing)、all\n"
	       "            或 default（北京、上海、广州）\n"
	       "  -a        配合 -c：在这些城市里自动挑最近的节点\n"
	       "  -r        重新识别线路、刷新推荐节点缓存（" CACHE_PATH "，默认 3 天有效）\n"
	       "  -o 运营商 ct,cu,cm,edu,cbn,other 或 all，逗号分隔（本机运营商排第一）；\n"
	       "            默认只测本机运营商，识别失败或用 -c 时默认 ct,cu,cm\n"
	       "  -6        用 IPv6 节点测（只支持自动选点和 -s）\n"
	       "  -s IP:端口 直接测某个节点（IPv6 写成 [地址]:端口）\n"
	       "  -n 流数   默认 8（1-%d）\n"
	       "  -t 秒     每个方向计时秒数，默认 4\n"
	       "  -w 秒     预热秒数（不计入），默认 1\n"
	       "  -d / -u   只测下行 / 只测上行\n"
	       "  -I 网卡   绑定出口网卡（多 WAN 时用）\n"
	       "  -l        列出内置节点\n"
	       "  -S        多线程测完再用 1 条连接测一轮（单线程对照）\n"
	       "  -j        每行输出一个 JSON 事件（给 LuCI 界面用）\n", MAXS);
}

int main(int argc, char **argv) {
	const char *cities = NULL, *ops = "ct,cu,cm", *direct = NULL;
	int opt, list = 0, autosel = 0, refresh = 0, ops_given = 0;
	while ((opt = getopt(argc, argv, "c:o:s:n:t:w:duI:arjS6lh")) != -1) {
		switch (opt) {
		case 'c': cities = optarg; break;
		case 'o': ops = optarg, ops_given = 1; break;
		case 's': direct = optarg; break;
		case 'n': g_streams = atoi(optarg); break;
		case 't': g_secs = atof(optarg); break;
		case 'w': g_warm = atof(optarg); break;
		case 'd': g_dir = 1; break;
		case 'u': g_dir = 2; break;
		case 'I': g_ifname = optarg; break;
		case 'a': autosel = 1; break;
		case 'r': refresh = 1; break;
		case 'S': g_single = 1; break;
		case '6': g_v6 = 1, g_cache = "/tmp/taier6.cache"; break;
		case 'j': g_json = 1; break;
		case 'l': list = 1; break;
		default: usage(); return opt == 'h' ? 0 : 2;
		}
	}
	if (g_streams < 1) g_streams = 1;
	if (g_streams > MAXS) g_streams = MAXS;
	if (g_secs < 1) g_secs = 1;
	if (g_warm < 0) g_warm = 0;

	if (list) {
		for (int i = 0, k = 0; i < NLOC; k += LOC_N[i++]) {
			printf("%-28s", loc_id(i));
			unsigned seen = 0;
			for (int j = 0; j < LOC_N[i]; j++) {
				int o = NODES[k + j].op;
				if (!(seen & 1u << o)) printf(" %s", OPCODE[o]), seen |= 1u << o;
			}
			printf("\n");
		}
		return 0;
	}

	unsigned opmask = 0;
	int oporder[6], nop = 0;
	for (const char *p = ops; *p; ) {
		size_t l = strcspn(p, ",");
		for (int o = 0; o < 6; o++)
			if ((l == 3 && !strncmp(p, "all", 3)) || (strlen(OPCODE[o]) == l && !strncmp(p, OPCODE[o], l)))
				if (!(opmask & 1u << o)) opmask |= 1u << o, oporder[nop++] = o;
		p += l + (p[l] == ',');
	}
	if (!nop && !direct) { fprintf(stderr, "运营商参数无效: %s\n", ops); return 2; }

	srand((unsigned)time(NULL) ^ (unsigned)getpid() << 8);
	for (size_t i = 0; i < sizeof g_chunk; i++) g_chunk[i] = rand() >> 7;
	g_tty = !g_json && isatty(2);
	struct sigaction sa = {.sa_handler = on_sig};
	sigaction(SIGINT, &sa, NULL);
	sigaction(SIGTERM, &sa, NULL);
	signal(SIGPIPE, SIG_IGN);

	if (g_v6 && cities) { fprintf(stderr, "IPv6 只支持自动选点（不能用 -c）\n"); return 2; }
	short sel[NLOC];
	int ns = 0, whole = 0;
	if (!direct) {
		if (!cities) {
			for (int i = 0; i < NLOC; i++) sel[ns++] = i;
			autosel = whole = 1;
		} else if (!strcmp(cities, "default")) {
			for (int i = 0; LOC_DEF[i] >= 0; i++) sel[ns++] = LOC_DEF[i];
		} else {
			for (const char *p = cities; *p; ) {
				size_t l = strcspn(p, ",");
				int hit = 0;
				for (int i = 0; i < NLOC; i++) {
					if (!((l == 3 && !strncmp(p, "all", 3)) || id_match(loc_id(i), p, l))) continue;
					hit = 1;
					int dup = 0;
					for (int j = 0; j < ns; j++) dup |= sel[j] == i;
					if (!dup) sel[ns++] = i;
				}
				if (!hit) fprintf(stderr, "没有匹配的节点: %.*s（用 -l 查看）\n", (int)l, p);
				p += l + (p[l] == ',');
			}
			if (!ns) return 2;
		}
		for (int i = 0, k = 0; i < NLOC; i++)
			for (int j = 0; j < LOC_N[i]; j++) g_node_loc[k++] = i;
	}

	if (direct) {
		char host[80], *h = host;
		snprintf(host, sizeof host, "%s", direct);
		int port = 65499;
		char *colon = strrchr(host, ':');
		if (*h == '[') { /* [v6]:端口 */
			char *rb = strchr(h, ']');
			if (rb) *rb = 0, port = rb[1] == ':' ? atoi(rb + 2) : port;
			h++;
		} else if (colon && strchr(host, ':') == colon) { /* v4:端口 */
			*colon = 0, port = atoi(colon + 1);
		}
		struct ep nd;
		if (port <= 0 || port > 65535 || !ep_parse(h, port, 5, &nd)) { fprintf(stderr, "地址无效: %s\n", direct); return 2; }
		const char *places[1] = {direct};
		print_header();
		test_slot(places, -1, &nd, 1);
	} else if (autosel) {
		run_auto(sel, ns, oporder, nop, whole, refresh, ops_given);
	} else {
		print_header();
		for (int si = 0; si < ns && !g_stop; si++) {
			int li = sel[si], base = loc_first_node(li);
			for (int oi = 0; oi < nop && !g_stop; oi++) {
				struct ep cand[MAXCAND];
				int nc = 0;
				for (int j = 0; j < LOC_N[li] && nc < MAXCAND; j++)
					if (NODES[base + j].op == oporder[oi]) cand[nc++] = ep4(NODES[base + j].ip, NODES[base + j].port, oporder[oi]);
				const char *places[MAXCAND] = {loc_id(li), loc_id(li), loc_id(li)};
				if (nc) test_slot(places, oporder[oi], cand, nc);
			}
		}
	}
	if (g_stop && g_held_key[0]) release(&g_held, g_held_key);
	if (g_tty && g_stop) fprintf(stderr, "\r\033[K");
	if (g_json) printf("{\"ev\":\"done\",\"stopped\":%s}\n", g_stop ? "true" : "false");
	return g_stop ? 130 : 0;
}
