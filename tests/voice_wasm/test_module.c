// Voice module for the host tests (interface 1): freestanding wasm32, zero imports.
// Variants (tests/voice_wasm/build-test-modules.sh): -DVARIANT_<name> builds a module that breaks
// one rule; the plain build is a correct module. Requests containing "@<word>" misbehave on purpose.
#ifndef MODULE_VERSION
#define MODULE_VERSION "0.0.1-test"
#endif
typedef unsigned int u32;
typedef unsigned long long u64;
typedef unsigned char u8;

extern unsigned char __heap_base;
static u32 heap_top, request_base;
static u32 align8(u32 x) { return (x + 7u) & ~7u; }

__attribute__((export_name("fv_alloc"))) u32 fv_alloc(u32 size)
{
    if (!heap_top) heap_top = align8((u32)&__heap_base);
    u32 p = heap_top, end = align8(p + size);
    u32 have = (u32)__builtin_wasm_memory_size(0) * 65536u;
    if (end > have && __builtin_wasm_memory_grow(0, (end - have + 65535u) / 65536u) == (unsigned long)-1) return 0;
    heap_top = end;
    return p;
}
#ifdef VARIANT_BAD_SIGNATURE
__attribute__((export_name("fv_free"))) void fv_free(u32 p) { (void)p; }
#else
__attribute__((export_name("fv_free"))) void fv_free(u32 p, u32 n) { (void)p; (void)n; }
#endif

#ifdef VARIANT_INITIALIZE
static int initialized;
__attribute__((export_name("_initialize"))) void initialize(void) { initialized = 1; }
#endif

__attribute__((export_name("fv_interface"))) int fv_interface(void)
{
#ifdef VARIANT_INTERFACE2
    return 2;
#else
    return 1;
#endif
}

static u32 len(const char *s) { u32 n = 0; while (s[n]) ++n; return n; }
static int find(const u8 *p, u32 n, const char *w)
{
    u32 m = len(w);
    for (u32 i = 0; i + m <= n; ++i) {
        u32 j = 0;
        while (j < m && p[i + j] == (u8)w[j]) ++j;
        if (j == m) return (int)i;
    }
    return -1;
}

// Output buffer for one response.
static u8 *ob;
static u32 on, ocap;
static void put(const char *s) { for (u32 i = 0; s[i] && on < ocap; ++i) ob[on++] = (u8)s[i]; }
static void putn(const u8 *s, u32 n) { for (u32 i = 0; i < n && on < ocap; ++i) ob[on++] = s[i]; }
static void begin(u32 cap) { ocap = cap; ob = (u8 *)fv_alloc(cap); on = 0; }
static u64 finish(void) { return ((u64)(u32)ob << 32) | on; }
static u64 text(const char *s) { begin(len(s)); put(s); return finish(); }

#ifdef VARIANT_STATEFUL
static u32 calls;
#endif

__attribute__((export_name("fv_init"))) u64 fv_init(u32 p, u32 n)
{
    int ok = find((const u8 *)p, n, "\"forevertas.capabilities/1\"") >= 0;
#ifdef VARIANT_INIT_REFUSES
    ok = 0;
#endif
#ifdef VARIANT_INITIALIZE
    ok = ok && initialized;
#endif
    request_base = heap_top;
    return text(ok ? "{\"ok\":true}" : "{\"ok\":false,\"error\":\"capabilities schema\"}");
}

volatile u32 sink;

// Copies `"key":<value>` from the request (string or number) into the response.
static void echo(const u8 *s, u32 n, const char *key, const char *keyText)
{
    int at = find(s, n, keyText);
    if (at < 0) return;
    u32 i = (u32)at + len(keyText), j = i;
    if (j < n && s[j] == '"') { ++j; while (j < n && s[j] != '"') ++j; ++j; }
    else while (j < n && s[j] != ',' && s[j] != '}') ++j;
    put(",\""); put(key); put("\":"); putn(s + i, j - i);
}

__attribute__((export_name("fv_understand"))) u64 fv_understand(u32 p, u32 n)
{
    const u8 *s = (const u8 *)p;
    if (find(s, n, "@trap") >= 0) __builtin_trap();
#ifdef VARIANT_TRAPS_ON_START
    if (find(s, n, "seek to the start") >= 0) __builtin_trap();
#endif
    if (find(s, n, "@loop") >= 0) for (;;) sink++;
    if (find(s, n, "@grow") >= 0) { while (__builtin_wasm_memory_grow(0, 16) != (unsigned long)-1) {} }
    if (find(s, n, "@bad") >= 0) return text("{\"kind\":");
    if (find(s, n, "@zero") >= 0) return 0;
    if (find(s, n, "@outside") >= 0) return ((u64)0xFFFFFF00u << 32) | 64u;
    if (find(s, n, "@huge") >= 0) {
        begin(70000);
        put("{\"interface\":1,\"kind\":\"none\",\"pad\":\"");
        while (on < 69990) put("x");
        put("\"}");
        return finish();
    }
#ifdef VARIANT_MANY_STEPS
    begin(4096);
#else
    begin(1024);
#endif
    put("{\"interface\":1");
    if (find(s, n, "@noid") < 0) echo(s, n, "id", "\"id\":");
    echo(s, n, "context_revision", "\"context_revision\":");
#ifdef VARIANT_STATEFUL
    // After the 4 self-test cases: only the repeated first case differs.
    if (++calls > 4) { put(",\"kind\":\"none\"}"); return finish(); }
#endif
#ifdef VARIANT_MANY_STEPS
    // "@many": 17 good steps, one over the limit; "@mangled": the last of them is no step.
    int mangled = find(s, n, "@mangled") >= 0;
    if (mangled || find(s, n, "@many") >= 0) {
        put(",\"kind\":\"program\",\"steps\":[");
        for (int i = 0; i < 17; ++i) {
            if (i) put(",");
#ifdef VARIANT_APP
            put(i == 16 && mangled ? "7" : "{\"capability\":\"app.viewer.play\",\"args\":{}}");
#else
            put(i == 16 && mangled ? "7" : "{\"capability\":\"viewer.seek\",\"args\":{\"event\":\"finish\"}}");
#endif
        }
        put("]");
    } else
#endif
    if (find(s, n, "@invalid") >= 0)  // well formed, but an argument the app does not have
        put(",\"kind\":\"program\",\"steps\":[{\"capability\":\"viewer.seek\",\"args\":{\"event\":\"finish\",\"shell\":\"rm -rf\"}}]");
    else if (find(s, n, "seek to the finish") >= 0)
        put(",\"kind\":\"program\",\"steps\":[{\"capability\":\"viewer.seek\",\"args\":{\"event\":\"finish\"}}]");
    else if (find(s, n, "open the map") >= 0)
        put(",\"kind\":\"program\",\"steps\":[{\"capability\":\"map.open\",\"args\":{}}]");
    else if (find(s, n, "app play fast") >= 0)
        put(",\"kind\":\"program\",\"steps\":[{\"capability\":\"app.viewer.play\",\"args\":{\"speed\":2}}]");
    else if (find(s, n, "app play") >= 0)
        put(",\"kind\":\"program\",\"steps\":[{\"capability\":\"app.viewer.play\",\"args\":{}}]");
    else if (find(s, n, "@nosteps") >= 0)
        put(",\"kind\":\"program\",\"steps\":[]");
    else if (find(s, n, "@spin") >= 0) {
        for (u32 i = 0; i < 100000u; ++i) sink += i;
        put(",\"kind\":\"none\"");
    } else if (find(s, n, "what if") >= 0)
        put(",\"kind\":\"refuse\",\"reason\":\"That sounds hypothetical. Nothing changed.\"");
    else
        put(",\"kind\":\"none\"");
    put(",\"say\":\"test\"}");
    heap_top = request_base;  // no state between requests: the next one reuses this memory
    return finish();
}

#if defined(VARIANT_APP) || defined(VARIANT_APP_INVALID)
// Modules for the app-level check: real capability names of the action surface.
__attribute__((export_name("fv_selftest"))) u64 fv_selftest(void)
{
    return text("{\"cases\":["
                "{\"request\":{\"interface\":1,\"id\":\"a1\",\"context_revision\":3,\"transcript\":\"app play\",\"final\":true,\"context\":{}},"
                "\"expect\":{\"kind\":\"program\",\"steps\":[{\"capability\":\"app.viewer.play\",\"args\":{}}]},\"must\":true},"
#ifdef VARIANT_APP_INVALID
                "{\"request\":{\"interface\":1,\"id\":\"a2\",\"context_revision\":3,\"transcript\":\"app play fast\",\"final\":true,\"context\":{}},"
                "\"expect\":{\"kind\":\"program\",\"steps\":[{\"capability\":\"app.viewer.play\",\"args\":{\"speed\":2}}]},\"must\":true},"
#endif
                "{\"request\":{\"interface\":1,\"id\":\"a3\",\"transcript\":\"hello\",\"final\":true,\"context\":{}},\"expect\":{\"kind\":\"none\"}}"
                "]}");
}
#elif !defined(VARIANT_NO_SELFTEST)
__attribute__((export_name("fv_selftest"))) u64 fv_selftest(void)
{
    return text("{\"cases\":["
                "{\"request\":{\"interface\":1,\"id\":\"t1\",\"context_revision\":7,\"transcript\":\"seek to the finish\",\"final\":true,\"context\":{}},"
                "\"expect\":{\"kind\":\"program\",\"steps\":[{\"capability\":\"viewer.seek\",\"args\":{\"event\":\"finish\"}}]},\"must\":true},"
                "{\"request\":{\"interface\":1,\"id\":\"t2\",\"transcript\":\"hello\",\"final\":true,\"context\":{}},\"expect\":{\"kind\":\"none\"}},"
                "{\"request\":{\"interface\":1,\"id\":\"t3\",\"transcript\":\"what if I jump\",\"final\":true,\"context\":{}},"
                "\"expect\":{\"kind\":\"refuse\",\"reason\":\"That sounds hypothetical. Nothing changed.\"}},"
#ifdef VARIANT_SELFTEST_FAILS
                "{\"request\":{\"interface\":1,\"id\":\"t4\",\"transcript\":\"hello\",\"final\":true,\"context\":{}},\"expect\":{\"kind\":\"refuse\"}},"
#endif
#ifdef VARIANT_SELFTEST_INVALID
                // matches its own expectation; only the app validator can refuse it
                "{\"request\":{\"interface\":1,\"id\":\"t7\",\"context_revision\":7,\"transcript\":\"jump @invalid\",\"final\":true,\"context\":{}},"
                "\"expect\":{\"kind\":\"program\",\"steps\":[{\"capability\":\"viewer.seek\",\"args\":{\"event\":\"finish\",\"shell\":\"rm -rf\"}}]}},"
#endif
#ifdef VARIANT_SELFTEST_OPTIONAL
                "{\"request\":{\"interface\":1,\"id\":\"t5\",\"transcript\":\"open the map\",\"final\":true,\"context\":{}},"
                "\"expect\":{\"kind\":\"program\",\"steps\":[{\"capability\":\"map.open\",\"args\":{}}]}},"
#endif
                "{\"request\":{\"interface\":1,\"id\":\"t6\",\"transcript\":\"spin @spin\",\"final\":true,\"context\":{}},\"expect\":{\"kind\":\"none\"}}"
                "]}");
}
#endif

__attribute__((export_name("fv_info"))) u64 fv_info(void)
{
#if defined(VARIANT_APP) || defined(VARIANT_APP_INVALID)
    return text("{\"name\":\"forevertas-voice-test\",\"version\":\"0.0.1-app\",\"interface\":1,\"requires\":[\"app.viewer.play\"],\"optional\":[],\"selftest\":{\"cases\":3}}");
#elif defined(VARIANT_REQUIRES_MISSING)
    return text("{\"name\":\"forevertas-voice-test\",\"version\":\"0.0.1-test\",\"interface\":1,\"requires\":[\"viewer.seek\",\"time.travel\"],\"optional\":[],\"selftest\":{\"cases\":4}}");
#else
    return text("{\"name\":\"forevertas-voice-test\",\"version\":\"" MODULE_VERSION "\",\"interface\":1,\"requires\":[\"viewer.seek\"],\"optional\":[\"map.open\"],\"built_from\":\"test\",\"selftest\":{\"cases\":4}}");
#endif
}

#ifdef VARIANT_IMPORT
extern void host_log(u32) __attribute__((import_module("env"), import_name("host_log")));
__attribute__((export_name("fv_poke"))) void fv_poke(void) { host_log(1); }
#endif

