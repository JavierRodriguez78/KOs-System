/* Test262 runner for KOs's JavaScript engine (#162, tools/js_test262.py).
 *
 * A static i386 Linux program with no C library: it links the same
 * freestanding libkosjs.a that KOs's renderer links (QuickJS, js_runtime.c,
 * js_math.c, js_page.c) and drives it through js_page.h with the renderer's
 * heap and stack. Only the start-up code and four system calls are Linux's.
 *
 * stdin carries jobs: a line "STRICT LENGTH\n" (STRICT 0 or 1), then LENGTH
 * bytes of script. For each job stdout gets the lines its print() calls wrote,
 * as "PRINT text", then one result line: "OK", or "THROWN|TIME|MEMORY|BROKEN
 * reason". usage: js_test262_host HEAP_KIB STACK_KIB TIME_MS */
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include "js_page.h"
#include "js_runtime.h"
#include "quickjs.h"

/* --- Linux i386 ------------------------------------------------------------ */

static int32_t sys(int32_t n, int32_t a, int32_t b, int32_t c) {
    int32_t r;
    __asm__ volatile("int $0x80" : "=a"(r) : "a"(n), "b"(a), "c"(b), "d"(c) : "memory");
    return r;
}
#define SYS_EXIT 1
#define SYS_READ 3
#define SYS_WRITE 4
#define SYS_CLOCK_GETTIME 265

static void __attribute__((noreturn)) quit(int code) {
    for (;;) sys(SYS_EXIT, code, 0, 0);
}

static void out(const char *p, uint32_t n) {
    while (n) {
        const int32_t w = sys(SYS_WRITE, 1, (int32_t)(uintptr_t)p, (int32_t)n);
        if (w <= 0) quit(3);
        p += w;
        n -= (uint32_t)w;
    }
}
static void outs(const char *s) { out(s, (uint32_t)strlen(s)); }

static uint64_t clock_us(int which) {
    int32_t ts[2] = {0, 0};
    sys(SYS_CLOCK_GETTIME, which, (int32_t)(uintptr_t)ts, 0);
    return (uint64_t)(uint32_t)ts[0] * 1000000u + (uint32_t)ts[1] / 1000u;
}
static uint64_t now_ms(void) { return clock_us(1) / 1000u; }
static uint64_t utc_us(void) { return clock_us(0); }

static void fatal(const char *why) {
    outs("BROKEN ");
    outs(why);
    outs("\n");
    quit(2);
}

/* stdin, buffered */
static uint8_t in_buf[65536];
static uint32_t in_pos, in_len;
static int in_byte(void) {
    if (in_pos == in_len) {
        const int32_t r = sys(SYS_READ, 0, (int32_t)(uintptr_t)in_buf, sizeof in_buf);
        if (r <= 0) return -1;
        in_pos = 0;
        in_len = (uint32_t)r;
    }
    return in_buf[in_pos++];
}

/* --- $262 and print ----------------------------------------------------------- */

static JSValue js_print(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    (void)this_val;
    outs("PRINT");
    for (int i = 0; i < argc; ++i) {
        const char *s = JS_ToCString(ctx, argv[i]);
        if (!s) return JS_EXCEPTION;
        outs(" ");
        for (const char *p = s; *p; ++p) out(*p == '\n' ? " " : p, 1);
        JS_FreeCString(ctx, s);
    }
    outs("\n");
    return JS_UNDEFINED;
}

static JSValue js_detach(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    (void)this_val; (void)argc;
    JS_DetachArrayBuffer(ctx, argv[0]);
    return JS_UNDEFINED;
}

static JSValue js_eval_script(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    (void)this_val; (void)argc;
    size_t len;
    const char *s = JS_ToCStringLen(ctx, &len, argv[0]);
    if (!s) return JS_EXCEPTION;
    JSValue r = JS_Eval(ctx, s, len, "<evalScript>", JS_EVAL_TYPE_GLOBAL);
    JS_FreeCString(ctx, s);
    return r;
}

static JSValue js_gc(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    (void)this_val; (void)argc; (void)argv;
    JS_RunGC(JS_GetRuntime(ctx));
    return JS_UNDEFINED;
}

static JSValue js_html_dda(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    (void)ctx; (void)this_val; (void)argc; (void)argv;
    return JS_NULL;
}

static JSValue add_helpers(JSContext *ctx);

static JSValue js_create_realm(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    (void)this_val; (void)argc; (void)argv;
    JSContext *realm = JS_NewContext(JS_GetRuntime(ctx));
    if (!realm) return JS_ThrowOutOfMemory(ctx);
    JSValue r = add_helpers(realm);
    JS_FreeContext(realm);                 /* its objects keep it alive */
    return r;
}

/* Returns the context's $262 */
static JSValue add_helpers(JSContext *ctx) {
    JSValue global = JS_GetGlobalObject(ctx);
    JS_SetPropertyStr(ctx, global, "print", JS_NewCFunction(ctx, js_print, "print", 1));
    JSValue o = JS_NewObject(ctx);
    JS_SetPropertyStr(ctx, o, "detachArrayBuffer", JS_NewCFunction(ctx, js_detach, "detachArrayBuffer", 1));
    JS_SetPropertyStr(ctx, o, "evalScript", JS_NewCFunction(ctx, js_eval_script, "evalScript", 1));
    JS_SetPropertyStr(ctx, o, "codePointRange", JS_NewCFunction(ctx, js_string_codePointRange, "codePointRange", 2));
    JS_SetPropertyStr(ctx, o, "global", JS_DupValue(ctx, global));
    JS_SetPropertyStr(ctx, o, "createRealm", JS_NewCFunction(ctx, js_create_realm, "createRealm", 0));
    JSValue dda = JS_NewCFunction(ctx, js_html_dda, "IsHTMLDDA", 0);
    JS_SetIsHTMLDDA(ctx, dda);
    JS_SetPropertyStr(ctx, o, "IsHTMLDDA", dda);
    JS_SetPropertyStr(ctx, o, "gc", JS_NewCFunction(ctx, js_gc, "gc", 0));
    JS_SetPropertyStr(ctx, global, "$262", JS_DupValue(ctx, o));
    JS_FreeValue(ctx, global);
    return o;
}

static void setup(JSContext *ctx) { JS_FreeValue(ctx, add_helpers(ctx)); }

/* --- jobs ------------------------------------------------------------------------ */

#define HEAP_MAX (64u << 20)
#define STACK_MAX (4u << 20)
#define SOURCE_MAX (4u << 20)
static uint8_t heap[HEAP_MAX] __attribute__((aligned(16)));
static uint8_t stack[STACK_MAX] __attribute__((aligned(16)));
static char source[SOURCE_MAX];

static uint32_t number(const char *s) {
    uint32_t v = 0;
    while (*s >= '0' && *s <= '9') v = v * 10u + (uint32_t)(*s++ - '0');
    return v;
}

static int main_c(int argc, char **argv) {
    if (argc != 4) fatal("usage: js_test262_host HEAP_KIB STACK_KIB TIME_MS");
    const uint32_t heap_bytes = number(argv[1]) * 1024u, stack_bytes = number(argv[2]) * 1024u;
    if (!heap_bytes || heap_bytes > HEAP_MAX || !stack_bytes || stack_bytes > STACK_MAX) fatal("bad limits");
    const struct js_page_limits limits = {heap, heap_bytes, stack, stack_bytes, number(argv[3]), now_ms, utc_us};
    kos_js_set_fatal(fatal);
    js_page_set_setup(setup);
    for (;;) {
        char line[32];
        uint32_t n = 0;
        int c;
        while ((c = in_byte()) >= 0 && c != '\n')
            if (n + 1u < sizeof line) line[n++] = (char)c;
        if (c < 0) return 0;
        line[n] = 0;
        const int strict = line[0] == '1';
        const uint32_t length = number(line + 2);
        if (length >= SOURCE_MAX) fatal("script too large");
        for (uint32_t i = 0; i < length; ++i) {
            if ((c = in_byte()) < 0) fatal("truncated job");
            source[i] = (char)c;
        }
        char message[512];
        enum js_page_result r = JS_PAGE_BROKEN;
        if (js_page_open(&limits) == 0)
            r = js_page_run(source, length, "test", strict ? JS_PAGE_STRICT : 0, message, sizeof message);
        else
            memcpy(message, "the engine did not start", 25);
        js_page_close();
        static const char *const names[] = {"OK", "THROWN ", "TIME ", "MEMORY ", "BROKEN "};
        outs(names[r]);
        if (r != JS_PAGE_OK) outs(message);
        outs("\n");
    }
}

void start_c(uint32_t *sp) { quit(main_c((int)sp[0], (char **)(sp + 1))); }
__asm__(".text\n.globl _start\n_start:\n"
        "    xorl %ebp, %ebp\n"
        "    movl %esp, %eax\n"
        "    andl $-16, %esp\n"
        "    subl $12, %esp\n"
        "    pushl %eax\n"
        "    call start_c\n"
        "    hlt\n");
