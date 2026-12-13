sc.true
// Regression probe: u64 array indexing must scale indices by 8 in all
// forms (sect arrays, locals, pointer casts, computed indices).
// Historical bug: index [1] on u64 arrays read at byte offset 1.
#import <io>
#import <mem>
#import <string>
sect.first
    u64 a[2];
    u8 blob[16];
EOS
sect.second
    u64 fds[2];
    u8 tail[8];
EOS
sect.arrs
    u8 block[32];
    u64 vals[8];
EOS
u64 fails = 0;
fn check(u8* tag, u64 got, u64 want) {
    u8 nb[32];
    if (got != want) {
        fails = fails + 1;
        eprint("FAIL ");
        eprint(tag);
        eprint(" got=");
        utoa(got, nb*adr);
        eprint(nb*adr);
        eprint(" want=");
        utoa(want, nb*adr);
        eprint(nb*adr);
        eprint("\n");
    }
}
fn sect_ptr_idx(u64 idx) -> u64 {
    u64* p = (u64*)arrs:vals*adr;
    return(p[idx]);
}
fn block_word_var(u64 idx) -> u64 {
    u64* bp = (u64*)arrs:block*adr;
    return(bp[idx]);
}
fn local_ptr_word(u64* p, u64 idx) -> u64 {
    return(p[idx]);
}
fn main(u64 argc, u64 argv, u64 envp) -> u64 {
    mem_init(1073741824);
    u64 loc[4];
    u64 i = 0;
    u64 acc = 0;
    loc[0] = 11;
    loc[1] = 22;
    loc[2] = 33;
    loc[3] = 44;
    arrs:vals[0] = 101;
    arrs:vals[1] = 202;
    arrs:vals[2] = 303;
    arrs:vals[3] = 404;
    arrs:vals[4] = 505;
    arrs:vals[5] = 606;
    arrs:vals[6] = 707;
    arrs:vals[7] = 808;
    arrs:block[0] = 10;
    arrs:block[1] = 20;
    arrs:block[8] = 30;
    arrs:block[9] = 31;
    arrs:block[16] = 40;
    second:fds[0] = 7001;
    second:fds[1] = 7002;
    first:a[0] = 8001;
    first:a[1] = 8002;
    // literal indices: locals, sect arrays
    check("loc1", loc[1], 22);
    check("loc2", loc[2], 33);
    check("sect1", arrs:vals[1], 202);
    check("sect2", arrs:vals[2], 303);
    check("fds1", second:fds[1], 7002);
    check("fds0", second:fds[0], 7001);
    check("a1", first:a[1], 8002);
    // variable indices
    i = 2;
    check("locI", loc[i], 33);
    check("sectI", arrs:vals[i], 303);
    i = 7;
    check("sectI7", arrs:vals[i], 808);
    // pointer casts (BLAKE2-style word loads)
    check("castP0", sect_ptr_idx(0), 101);
    check("castP1", sect_ptr_idx(1), 202);
    check("castP3", sect_ptr_idx(3), 404);
    check("castP7", sect_ptr_idx(7), 808);
    check("bp1", block_word_var(1), 7966);
    check("bp2", block_word_var(2), 40);
    check("lp1", local_ptr_word(loc*adr, 1), 22);
    check("lpI", local_ptr_word(loc*adr, i - 5), 33);
    // computed indices in loops
    i = 0;
    acc = 0;
    while (i < 8) {
        acc = acc + arrs:vals[i];
        i = i + 1;
    }
    check("sumSect", acc, 3636);
    acc = 0;
    i = 1;
    while (i < 5) {
        acc = acc + arrs:vals[i * 2 - 1];
        i = i + 1;
    }
    check("sumOdd", acc, 2020);
    check("exprIdx", arrs:vals[3 - 1] + arrs:vals[3 + 1], 808);
    if (fails != 0) {
        eprint("u64_index_probe: FAILURES\n");
        return(1);
    }
    eprint("u64_index_probe: PASS\n");
    return(0);
}
