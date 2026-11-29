sc.true

// The literal module name is resolved as a path by the hosted loader if no
// explicit wand_p46_register_path() call provided a registry entry first.
fn main(u64 argc, u64 argv, u64 envp) -> u64 {
    jmpto "worker_module.wexp" {
        u64 input_value = argc + 21;
        return(input_value);
    }
    return(input_value);
}
