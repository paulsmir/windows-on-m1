/* Minimal SHA-256 file utility for stock ARM64 Windows Setup/WinPE.
 *
 * The WinPE build is freestanding and imports only KERNEL32 file/console APIs.
 * Build the algorithm as a native host test with -DSHA256_HOST_TEST.
 */

typedef unsigned char u8;
typedef unsigned int u32;
typedef unsigned long long u64;

typedef struct {
    u32 state[8];
    u64 byte_count;
    u8 block[64];
    u32 block_used;
} sha256_context;

static const u32 sha256_k[64] = {
    0x428a2f98U, 0x71374491U, 0xb5c0fbcfU, 0xe9b5dba5U,
    0x3956c25bU, 0x59f111f1U, 0x923f82a4U, 0xab1c5ed5U,
    0xd807aa98U, 0x12835b01U, 0x243185beU, 0x550c7dc3U,
    0x72be5d74U, 0x80deb1feU, 0x9bdc06a7U, 0xc19bf174U,
    0xe49b69c1U, 0xefbe4786U, 0x0fc19dc6U, 0x240ca1ccU,
    0x2de92c6fU, 0x4a7484aaU, 0x5cb0a9dcU, 0x76f988daU,
    0x983e5152U, 0xa831c66dU, 0xb00327c8U, 0xbf597fc7U,
    0xc6e00bf3U, 0xd5a79147U, 0x06ca6351U, 0x14292967U,
    0x27b70a85U, 0x2e1b2138U, 0x4d2c6dfcU, 0x53380d13U,
    0x650a7354U, 0x766a0abbU, 0x81c2c92eU, 0x92722c85U,
    0xa2bfe8a1U, 0xa81a664bU, 0xc24b8b70U, 0xc76c51a3U,
    0xd192e819U, 0xd6990624U, 0xf40e3585U, 0x106aa070U,
    0x19a4c116U, 0x1e376c08U, 0x2748774cU, 0x34b0bcb5U,
    0x391c0cb3U, 0x4ed8aa4aU, 0x5b9cca4fU, 0x682e6ff3U,
    0x748f82eeU, 0x78a5636fU, 0x84c87814U, 0x8cc70208U,
    0x90befffaU, 0xa4506cebU, 0xbef9a3f7U, 0xc67178f2U
};

static u32 rotate_right(u32 value, u32 count) {
    return (value >> count) | (value << (32U - count));
}

static void copy_bytes(u8 *destination, const u8 *source, u32 count) {
    u32 index;
    for (index = 0; index < count; ++index) destination[index] = source[index];
}

static void sha256_transform(sha256_context *context, const u8 block[64]) {
    u32 words[64];
    u32 a, b, c, d, e, f, g, h, index;
    for (index = 0; index < 16; ++index) {
        words[index] = ((u32)block[index * 4] << 24) |
                       ((u32)block[index * 4 + 1] << 16) |
                       ((u32)block[index * 4 + 2] << 8) |
                       (u32)block[index * 4 + 3];
    }
    for (index = 16; index < 64; ++index) {
        u32 s0 = rotate_right(words[index - 15], 7) ^
                 rotate_right(words[index - 15], 18) ^
                 (words[index - 15] >> 3);
        u32 s1 = rotate_right(words[index - 2], 17) ^
                 rotate_right(words[index - 2], 19) ^
                 (words[index - 2] >> 10);
        words[index] = words[index - 16] + s0 + words[index - 7] + s1;
    }
    a = context->state[0]; b = context->state[1];
    c = context->state[2]; d = context->state[3];
    e = context->state[4]; f = context->state[5];
    g = context->state[6]; h = context->state[7];
    for (index = 0; index < 64; ++index) {
        u32 big1 = rotate_right(e, 6) ^ rotate_right(e, 11) ^ rotate_right(e, 25);
        u32 choose = (e & f) ^ ((~e) & g);
        u32 temporary1 = h + big1 + choose + sha256_k[index] + words[index];
        u32 big0 = rotate_right(a, 2) ^ rotate_right(a, 13) ^ rotate_right(a, 22);
        u32 majority = (a & b) ^ (a & c) ^ (b & c);
        u32 temporary2 = big0 + majority;
        h = g; g = f; f = e; e = d + temporary1;
        d = c; c = b; b = a; a = temporary1 + temporary2;
    }
    context->state[0] += a; context->state[1] += b;
    context->state[2] += c; context->state[3] += d;
    context->state[4] += e; context->state[5] += f;
    context->state[6] += g; context->state[7] += h;
}

static void sha256_initialize(sha256_context *context) {
    static const u32 initial[8] = {
        0x6a09e667U, 0xbb67ae85U, 0x3c6ef372U, 0xa54ff53aU,
        0x510e527fU, 0x9b05688cU, 0x1f83d9abU, 0x5be0cd19U
    };
    u32 index;
    for (index = 0; index < 8; ++index) context->state[index] = initial[index];
    context->byte_count = 0;
    context->block_used = 0;
}

static void sha256_update(sha256_context *context, const u8 *data, u32 length) {
    context->byte_count += length;
    while (length != 0) {
        u32 available = 64U - context->block_used;
        u32 take = length < available ? length : available;
        copy_bytes(context->block + context->block_used, data, take);
        context->block_used += take;
        data += take;
        length -= take;
        if (context->block_used == 64U) {
            sha256_transform(context, context->block);
            context->block_used = 0;
        }
    }
}

static void sha256_finish(sha256_context *context, u8 digest[32]) {
    u64 bit_count = context->byte_count * 8U;
    u32 index;
    context->block[context->block_used++] = 0x80U;
    if (context->block_used > 56U) {
        while (context->block_used < 64U) context->block[context->block_used++] = 0;
        sha256_transform(context, context->block);
        context->block_used = 0;
    }
    while (context->block_used < 56U) context->block[context->block_used++] = 0;
    for (index = 0; index < 8; ++index) {
        context->block[63U - index] = (u8)(bit_count >> (index * 8U));
    }
    sha256_transform(context, context->block);
    for (index = 0; index < 8; ++index) {
        digest[index * 4] = (u8)(context->state[index] >> 24);
        digest[index * 4 + 1] = (u8)(context->state[index] >> 16);
        digest[index * 4 + 2] = (u8)(context->state[index] >> 8);
        digest[index * 4 + 3] = (u8)context->state[index];
    }
}

static int bytes_equal(const u8 *left, const u8 *right, u32 count) {
    u32 index;
    for (index = 0; index < count; ++index) if (left[index] != right[index]) return 0;
    return 1;
}

static int sha256_self_test(void) {
    /* abc SHA-256: ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad */
    static const u8 expected[32] = {
        0xba, 0x78, 0x16, 0xbf, 0x8f, 0x01, 0xcf, 0xea,
        0x41, 0x41, 0x40, 0xde, 0x5d, 0xae, 0x22, 0x23,
        0xb0, 0x03, 0x61, 0xa3, 0x96, 0x17, 0x7a, 0x9c,
        0xb4, 0x10, 0xff, 0x61, 0xf2, 0x00, 0x15, 0xad
    };
    static const u8 abc[3] = { 'a', 'b', 'c' };
    sha256_context context;
    u8 digest[32];
    sha256_initialize(&context);
    sha256_update(&context, abc, 3);
    sha256_finish(&context, digest);
    return bytes_equal(digest, expected, 32);
}

#ifdef SHA256_HOST_TEST
#include <stdio.h>
#include <string.h>

int main(int argc, char **argv) {
    sha256_context context;
    u8 digest[32];
    FILE *file;
    u8 buffer[65536];
    size_t received;
    u32 index;
    if (!sha256_self_test()) return 10;
    if (argc == 2 && strcmp(argv[1], "--self-test") == 0) return 0;
    if (argc != 2) return 2;
    file = fopen(argv[1], "rb");
    if (!file) return 3;
    sha256_initialize(&context);
    while ((received = fread(buffer, 1, sizeof(buffer), file)) != 0)
        sha256_update(&context, buffer, (u32)received);
    if (ferror(file)) { fclose(file); return 4; }
    fclose(file);
    sha256_finish(&context, digest);
    for (index = 0; index < 32; ++index) printf("%02x", digest[index]);
    printf("\n");
    return 0;
}
#else
typedef int BOOL;
typedef void *HANDLE;
typedef const void *LPCVOID;
typedef void *LPVOID;
typedef const char *LPCSTR;
#define DLLIMPORT __declspec(dllimport)
#define WINAPI
DLLIMPORT HANDLE WINAPI CreateFileA(LPCSTR, u32, u32, LPVOID, u32, u32, HANDLE);
DLLIMPORT BOOL WINAPI ReadFile(HANDLE, LPVOID, u32, u32 *, LPVOID);
DLLIMPORT BOOL WINAPI CloseHandle(HANDLE);
DLLIMPORT HANDLE WINAPI GetStdHandle(u32);
DLLIMPORT BOOL WINAPI WriteFile(HANDLE, LPCVOID, u32, u32 *, LPVOID);
DLLIMPORT void WINAPI ExitProcess(u32);

enum {
    STD_OUTPUT_HANDLE = (u32)-11,
    STD_ERROR_HANDLE = (u32)-12,
    STD_INPUT_HANDLE = (u32)-10,
    GENERIC_READ = 0x80000000U,
    FILE_SHARE_READ = 0x00000001U,
    FILE_SHARE_WRITE = 0x00000002U,
    OPEN_EXISTING = 3,
    FILE_ATTRIBUTE_NORMAL = 0x00000080U,
    PATH_CAPACITY = 1024,
    READ_CAPACITY = 65536
};

static u8 read_buffer[READ_CAPACITY];
static char input_path[PATH_CAPACITY];

static u32 string_length(const char *text) {
    u32 length = 0;
    while (text[length] != '\0') ++length;
    return length;
}

static void write_text(HANDLE output, const char *text) {
    u32 ignored;
    WriteFile(output, text, string_length(text), &ignored, (LPVOID)0);
}

static void fail(const char *message, u32 code) {
    write_text(GetStdHandle(STD_ERROR_HANDLE), message);
    write_text(GetStdHandle(STD_ERROR_HANDLE), "\r\n");
    ExitProcess(code);
}

void mainCRTStartup(void) {
    HANDLE input;
    HANDLE standard_input;
    HANDLE output;
    sha256_context context;
    u8 digest[32];
    char hexadecimal[67];
    static const char digits[] = "0123456789abcdef";
    u32 received;
    u32 index;

    if (!sha256_self_test()) fail("SHA256 self-test failed", 10);
    standard_input = GetStdHandle(STD_INPUT_HANDLE);
    if (!ReadFile(standard_input, input_path, PATH_CAPACITY - 1, &received, (LPVOID)0))
        fail("Path read failed", 2);
    while (received != 0 &&
           (input_path[received - 1] == '\r' || input_path[received - 1] == '\n'))
        --received;
    if (received == 0 || received >= PATH_CAPACITY) fail("Path is empty or too long", 2);
    input_path[received] = '\0';
    input = CreateFileA(input_path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                        (LPVOID)0, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, (HANDLE)0);
    if (input == (HANDLE)(long long)-1) fail("Input open failed", 3);
    sha256_initialize(&context);
    for (;;) {
        if (!ReadFile(input, read_buffer, READ_CAPACITY, &received, (LPVOID)0))
            fail("Input read failed", 4);
        if (received == 0) break;
        sha256_update(&context, read_buffer, received);
    }
    CloseHandle(input);
    sha256_finish(&context, digest);
    for (index = 0; index < 32; ++index) {
        hexadecimal[index * 2] = digits[digest[index] >> 4];
        hexadecimal[index * 2 + 1] = digits[digest[index] & 15U];
    }
    hexadecimal[64] = '\r'; hexadecimal[65] = '\n'; hexadecimal[66] = '\0';
    output = GetStdHandle(STD_OUTPUT_HANDLE);
    write_text(output, hexadecimal);
    ExitProcess(0);
}
#endif
