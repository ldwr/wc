import std::io

pub struct CliOptions {
    pub verbose: bool,
    pub output_path: ?str,
    pub max_jobs: u32,
}

pub fn parseArgs(args: []str) -> CliOptions! {
    var mut opts = CliOptions { verbose: false, output_path: none, max_jobs: 4 }
    var mut i: usize = 1
    while i < args.len {
        var arg = args[i]
        if arg == "-v" || arg == "--verbose" {
            opts.verbose = true
        } else if arg == "-o" {
            i += 1
            if i < args.len {
                opts.output_path = args[i]
            }
        } else if arg == "--" {
            break
        } else {
            i += 1
            continue
        }
        i += 1
    }
    return opts
}
