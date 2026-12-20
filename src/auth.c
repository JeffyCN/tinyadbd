#include "adb_proto.h"

#if defined(TINYADBD_AUTH_PASSWORD) || defined(TINYADBD_AUTH_RSA)

bool auth_is_required(void)
{
	const char *v = ta_getenv("ADB_SECURE");
	return v != NULL && ta_strcmp(v, "0") != 0;
}

#endif

#ifdef TINYADBD_AUTH_PASSWORD

const char *auth_password_cmd(void)
{
	const char *cmd = ta_getenv("ADBD_AUTH_COMMAND");
	return (cmd && cmd[0]) ? cmd : "/usr/bin/adbd-auth.sh";
}

bool auth_password_supported(void)
{
	struct ta_stat st;
	if (ta_stat(auth_password_cmd(), &st, true) < 0)
		return false;
	return S_ISREG(st.mode) && (st.mode & 0111) != 0;
}

#endif

#ifdef TINYADBD_AUTH_RSA

#define RSA_WORDS 64
#define RSA_BYTES (RSA_WORDS * 4)

struct android_rsa_key {
	uint32_t modulus_size_words;
	uint32_t n0inv;
	uint32_t n[RSA_WORDS];
	uint32_t rr[RSA_WORDS];
	uint32_t exponent;
};
_Static_assert(sizeof(struct android_rsa_key) == 524, "android_rsa_key size");

static int b64_val(uint8_t c)
{
	if (c >= 'A' && c <= 'Z')
		return c - 'A';
	if (c >= 'a' && c <= 'z')
		return c - 'a' + 26;
	if (c >= '0' && c <= '9')
		return c - '0' + 52;
	if (c == '+')
		return 62;
	if (c == '/')
		return 63;
	return -1;
}

static ssize_t b64_decode(const char *in, size_t in_len, uint8_t *out, size_t out_cap)
{
	size_t oi = 0;
	uint32_t acc = 0;
	int bits = 0;
	for (size_t i = 0; i < in_len; i++) {
		uint8_t c = (uint8_t)in[i];
		if (c == '=')
			break;
		int v = b64_val(c);
		if (v < 0)
			return -1;
		acc = (acc << 6) | (uint32_t)v;
		bits += 6;
		if (bits >= 8) {
			bits -= 8;
			if (oi >= out_cap)
				return -1;
			out[oi++] = (uint8_t)(acc >> bits);
		}
	}
	return (ssize_t)oi;
}

static bool bn_ge(const uint32_t a[RSA_WORDS], const uint32_t b[RSA_WORDS])
{
	for (int i = RSA_WORDS - 1; i >= 0; i--) {
		if (a[i] != b[i])
			return a[i] > b[i];
	}
	return true;
}

static void mont_mul(const struct android_rsa_key *key,
		     const uint32_t a[RSA_WORDS], const uint32_t b[RSA_WORDS],
		     uint32_t out[RSA_WORDS])
{
	uint32_t c[RSA_WORDS];
	memset(c, 0, sizeof(c));
	uint32_t top = 0;

	for (int i = 0; i < RSA_WORDS; i++) {
		uint64_t ai = a[i];
		uint64_t A = (uint64_t)c[0] + ai * b[0];
		uint32_t d = (uint32_t)A * key->n0inv;
		uint64_t B = (uint64_t)(uint32_t)A + (uint64_t)d * key->n[0];
		A >>= 32;
		B >>= 32;

		for (int j = 1; j < RSA_WORDS; j++) {
			A += (uint64_t)c[j] + ai * b[j];
			B += (uint64_t)(uint32_t)A + (uint64_t)d * key->n[j];
			c[j - 1] = (uint32_t)B;
			A >>= 32;
			B >>= 32;
		}
		uint64_t hi = (uint64_t)top + A + B;
		c[RSA_WORDS - 1] = (uint32_t)hi;
		top = (uint32_t)(hi >> 32);
	}

	if (top != 0 || bn_ge(c, key->n)) {
		uint64_t borrow = 0;
		for (int i = 0; i < RSA_WORDS; i++) {
			uint64_t diff = (uint64_t)c[i] - (uint64_t)key->n[i] - borrow;
			c[i] = (uint32_t)diff;
			borrow = (diff >> 63) & 1;
		}
	}
	memcpy(out, c, sizeof(c));
}

static bool rsa_verify_key(const struct android_rsa_key *key,
			   const uint8_t token[ADB_AUTH_TOKEN_SIZE],
			   const uint8_t sig[RSA_BYTES])
{
	if (key->modulus_size_words != RSA_WORDS)
		return false;
	if (key->exponent < 3 || (key->exponent & 1) == 0)
		return false;
	if ((key->n[0] & 1) == 0)
		return false;

	/* Convert big-endian signature bytes to little-endian 32-bit words */
	uint32_t s_words[RSA_WORDS];
	for (int i = 0; i < RSA_WORDS; i++) {
		int off = (RSA_WORDS - 1 - i) * 4;
		s_words[i] = ((uint32_t)sig[off] << 24) |
			     ((uint32_t)sig[off + 1] << 16) |
			     ((uint32_t)sig[off + 2] << 8) |
			     (uint32_t)sig[off + 3];
	}
	if (bn_ge(s_words, key->n))
		return false;

	uint32_t one[RSA_WORDS];
	uint32_t base[RSA_WORDS];
	uint32_t acc[RSA_WORDS];
	memset(one, 0, sizeof(one));
	one[0] = 1;

	mont_mul(key, s_words, key->rr, base);
	mont_mul(key, one, key->rr, acc);

	int top_bit = 31;
	while (top_bit > 0 && ((key->exponent >> top_bit) & 1) == 0)
		top_bit--;
	for (int b = top_bit; b >= 0; b--) {
		mont_mul(key, acc, acc, acc);
		if ((key->exponent >> b) & 1)
			mont_mul(key, acc, base, acc);
	}
	mont_mul(key, acc, one, acc);

	/* Convert result words back to big-endian bytes */
	uint8_t dec[RSA_BYTES];
	for (int i = 0; i < RSA_WORDS; i++) {
		uint32_t w = acc[RSA_WORDS - 1 - i];
		dec[i * 4 + 0] = (uint8_t)(w >> 24);
		dec[i * 4 + 1] = (uint8_t)(w >> 16);
		dec[i * 4 + 2] = (uint8_t)(w >> 8);
		dec[i * 4 + 3] = (uint8_t)w;
	}

	/* PKCS#1 v1.5 SHA-1 DigestInfo prefix (15 bytes) */
	static const uint8_t sha1_der[15] = {
		0x30, 0x21, 0x30, 0x09, 0x06, 0x05, 0x2b, 0x0e,
		0x03, 0x02, 0x1a, 0x05, 0x00, 0x04, 0x14,
	};

	uint8_t expected[RSA_BYTES];
	expected[0] = 0x00;
	expected[1] = 0x01;
	memset(expected + 2, 0xff, RSA_BYTES - 3 - sizeof(sha1_der) - ADB_AUTH_TOKEN_SIZE);
	expected[RSA_BYTES - 1 - sizeof(sha1_der) - ADB_AUTH_TOKEN_SIZE] = 0x00;
	memcpy(expected + RSA_BYTES - sizeof(sha1_der) - ADB_AUTH_TOKEN_SIZE,
	       sha1_der, sizeof(sha1_der));
	memcpy(expected + RSA_BYTES - ADB_AUTH_TOKEN_SIZE, token, ADB_AUTH_TOKEN_SIZE);

	/* Constant-time comparison */
	uint8_t diff = 0;
	for (size_t i = 0; i < RSA_BYTES; i++)
		diff |= dec[i] ^ expected[i];
	return diff == 0;
}

static bool verify_key_file(const char *path,
			    const uint8_t token[ADB_AUTH_TOKEN_SIZE],
			    const uint8_t sig[RSA_BYTES])
{
	int fd = ta_open(path, O_RDONLY | O_CLOEXEC, 0);
	if (fd < 0)
		return false;

	char buf[16384];
	size_t len = 0;
	while (len < sizeof(buf) - 1) {
		ssize_t n = ta_read(fd, buf + len, sizeof(buf) - 1 - len);
		if (n < 0) {
			if (ta_errno() == EINTR)
				continue;
			break;
		}
		if (n == 0)
			break;
		len += (size_t)n;
	}
	ta_close(fd);
	buf[len] = '\0';

	const char *p = buf;
	const char *end = buf + len;
	while (p < end) {
		while (p < end && (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n'))
			p++;
		const char *line_end = p;
		while (line_end < end && *line_end != '\n' && *line_end != '\r')
			line_end++;
		if (p < line_end && *p != '#') {
			const char *tok_end = p;
			while (tok_end < line_end && *tok_end != ' ' && *tok_end != '\t')
				tok_end++;
			struct android_rsa_key key;
			ssize_t dec_len = b64_decode(p, (size_t)(tok_end - p),
						     (uint8_t *)&key, sizeof(key));
			if (dec_len == (ssize_t)sizeof(key) &&
			    rsa_verify_key(&key, token, sig))
				return true;
		}
		p = line_end;
	}
	return false;
}

int auth_generate_token(uint8_t token[ADB_AUTH_TOKEN_SIZE])
{
	int fd = ta_open("/dev/urandom", O_RDONLY | O_CLOEXEC, 0);
	if (fd < 0)
		return -1;
	int rc = ta_read_all(fd, token, ADB_AUTH_TOKEN_SIZE);
	ta_close(fd);
	return rc;
}

bool auth_rsa_verify(const uint8_t token[ADB_AUTH_TOKEN_SIZE],
		     const uint8_t *sig, size_t sig_len)
{
	static const char *const key_paths[] = {
		"/adb_keys",
		"/data/misc/adb/adb_keys",
	};
	if (sig_len != RSA_BYTES)
		return false;
	for (size_t i = 0; i < sizeof(key_paths) / sizeof(key_paths[0]); i++) {
		if (verify_key_file(key_paths[i], token, sig))
			return true;
	}
	return false;
}

#endif /* TINYADBD_AUTH_RSA */
