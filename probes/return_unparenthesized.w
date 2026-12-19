sc.false

// Regression: `return expr;` (unparenthesized) must return expr, not 0.
// The parser used to treat it as a bare `return 0;` plus a discarded
// expression statement, silently dropping calls like `return syscall(...)`.

extern fn syscall(u64 num, u64 a1, u64 a2, u64 a3, u64 a4, u64 a5, u64 a6) -> i64;

fn addone(u64 x) -> u64 { return x + 1; }

export fn main(i32 argc, u64 argv) -> i32 {
    (void)argc; (void)argv;
    return addone(41);
}