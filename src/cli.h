#pragma once
#include "gyldan/cowar/restore.h"
#include <charconv>
#include <iostream>

namespace gyldan::cowar {
enum class Mode { unset, create, list, extract, verify };

struct Command {
    Mode mode = Mode::unset;
    fs::path archive, base = ".";
    bool verbose = false;
    Options options;
    std::vector<fs::path> operands;
};

inline void usage(std::ostream &out) {
    out << "cowar -c [-v] -f ARCHIVE [-C DIR] [--page-size 4K|64K] [--exclude PATTERN] [--apfs-seed] [TREE]\n"
           "cowar -t[v] -f ARCHIVE\ncowar --verify -f ARCHIVE\n"
           "cowar -x[v] -f ARCHIVE [-C PARENT] NEW-DIRECTORY\n"
           "Create captures one tree (default .). Extract installs a new directory without overwriting.\n"
           "Options: --create --list --extract --file --directory --verbose --exact --allow-native-streams\n"
           "Extraction: --max-output-bytes N bounds total stream lengths including holes.\n"
           "Creation: --apfs-seed tries an eligible dense same-volume seed, with ordinary fallback.\n"
           "Partial capture/restore: --omit-streams; create: --omit-reparse; extract: --trusted-links.\n"
           "Archives must be named, seekable files. Exit 0 complete, 2 error, 3 completed with fidelity limits.\n";
}

inline ByteCount parse_page(std::string v) {
    std::uint64_t scale = 1;
    for (auto suffix : {"KiB", "kiB", "K", "k"}) {
        if (v.ends_with(suffix)) {
            v.resize(v.size() - std::string_view(suffix).size());
            scale = 1024;
            break;
        }
    }
    require(!v.empty() && v.size() < 9 && v.find_first_not_of("0123456789") == v.npos,
            "invalid page size");
    auto p = ByteCount::bytes(std::stoull(v) * scale);
    valid_page(p);
    return p;
}

template <class IO> Command parse(const std::vector<fs::path> &args) {
    Command cmd;
    bool ended = false, budget_set = false;
    auto set = [&](Mode m) {
        require(cmd.mode == Mode::unset, "choose exactly one operation");
        cmd.mode = m;
    };
    for (std::size_t i = 0; i < args.size(); ++i) {
        auto arg = IO::name(args[i]);
        auto value = [&](std::string in) -> fs::path {
            if (!in.empty()) {
                return IO::decode(in, IO::platform());
            }
            require(i + 1 < args.size(), "option requires an argument");
            return args[++i];
        };
        if (ended || arg.empty() || arg == "-" || arg.front() != '-') {
            cmd.operands.push_back(args[i]);
            continue;
        }
        if (arg == "--") {
            ended = true;
            continue;
        }
        if (arg.starts_with("--")) {
            auto pos = arg.find('=');
            auto key = arg.substr(0, pos);
            auto rest = pos == arg.npos ? std::string{} : arg.substr(pos + 1);
            if (pos != arg.npos) {
                require(!rest.empty() &&
                            (key == "--file" || key == "--directory" || key == "--page-size" ||
                             key == "--exclude" || key == "--max-output-bytes"),
                        "invalid option value");
            }
            if (key == "--create") {
                set(Mode::create);
            } else if (key == "--list") {
                set(Mode::list);
            } else if (key == "--extract") {
                set(Mode::extract);
            } else if (key == "--verify") {
                set(Mode::verify);
            } else if (key == "--verbose") {
                cmd.verbose = true;
            } else if (key == "--file") {
                require(cmd.archive.empty(), "duplicate archive");
                cmd.archive = value(rest);
            } else if (key == "--directory") {
                cmd.base = value(rest);
            } else if (key == "--page-size") {
                cmd.options.page = parse_page(IO::name(value(rest)));
            } else if (key == "--max-output-bytes") {
                require(!budget_set, "duplicate output budget");
                auto text = IO::name(value(rest));
                std::uint64_t bytes{};
                auto result = std::from_chars(text.data(), text.data() + text.size(), bytes);
                require(result.ec == std::errc{} && result.ptr == text.data() + text.size() &&
                            ByteCount::bytes(bytes) <= max_logical,
                        "invalid output budget");
                cmd.options.output_limit = ByteCount::bytes(bytes);
                budget_set = true;
            } else if (key == "--exclude") {
                cmd.options.excludes.push_back(IO::name(value(rest)));
            } else if (key == "--apfs-seed") {
                cmd.options.apfs_seed = true;
            } else if (key == "--omit-streams") {
                cmd.options.omit_streams = true;
            } else if (key == "--omit-reparse") {
                cmd.options.omit_reparse = true;
            } else if (key == "--trusted-links") {
                cmd.options.trusted_links = true;
            } else if (key == "--exact") {
                cmd.options.fidelity = Fidelity::exact;
            } else if (key == "--allow-native-streams") {
                cmd.options.allow_streams = true;
            } else {
                throw std::runtime_error("unknown option: " + display(key));
            }
            continue;
        }
        for (std::size_t j = 1; j < arg.size(); ++j) {
            switch (arg[j]) {
            case 'c':
                set(Mode::create);
                break;
            case 't':
                set(Mode::list);
                break;
            case 'x':
                set(Mode::extract);
                break;
            case 'v':
                cmd.verbose = true;
                break;
            case 'C':
                cmd.base = value(arg.substr(j + 1));
                j = arg.size();
                break;
            case 'f':
                require(cmd.archive.empty(), "duplicate archive");
                cmd.archive = value(arg.substr(j + 1));
                j = arg.size();
                break;
            default:
                throw std::runtime_error("unknown short option");
            }
        }
    }
    require(cmd.mode != Mode::unset && !cmd.archive.empty() && cmd.archive.filename() != "-",
            "select an operation and a named archive file (- is unsupported)");
    require(cmd.mode == Mode::create ||
                (!cmd.options.page && cmd.options.excludes.empty() && !cmd.options.apfs_seed),
            "creation-only option");
    require(!budget_set || cmd.mode == Mode::extract, "output budget is extraction-only");
    require((cmd.mode == Mode::create || cmd.mode == Mode::extract) ||
                (cmd.options.fidelity != Fidelity::exact && !cmd.options.omit_streams),
            "fidelity options require create or extract");
    require(!cmd.options.allow_streams || cmd.mode == Mode::extract,
            "stream replay is extraction-only");
    require(!(cmd.options.fidelity == Fidelity::exact &&
              (cmd.options.omit_streams || cmd.options.omit_reparse)),
            "exact fidelity cannot authorize omissions");
    require(!(cmd.options.allow_streams && cmd.options.omit_streams),
            "conflicting stream policies");
    require(!cmd.options.trusted_links || cmd.mode == Mode::extract,
            "trusted links are extraction-only");
    require(!cmd.options.omit_reparse || cmd.mode == Mode::create,
            "reparse omission is creation-only");
    return cmd;
}

template <class IO, class Traits = StandardTraits> int run(const Command &cmd) {
    auto parent = [](const fs::path &p) {
        return p.has_parent_path() ? p.parent_path() : fs::path(".");
    };
    auto archdir = IO::root(parent(cmd.archive));
    auto archname = IO::name(cmd.archive.filename());
    Stats stats;
    std::vector<std::string> loss;
    if (cmd.mode == Mode::create) {
        require(cmd.operands.size() <= 1, "create takes one source tree");
        auto path = cmd.base / (cmd.operands.empty() ? fs::path(".") : cmd.operands.front());
        auto root = IO::root(path);
        auto dest = fs::weakly_canonical(parent(cmd.archive));
        for (auto cursor = dest;; cursor = cursor.parent_path()) {
            require(IO::root(cursor).identity != root.identity,
                    "archive destination is inside its source");
            if (cursor == cursor.root_path()) {
                break;
            }
        }
        staged<IO>(archdir, archname, [&](const Node &wrapper) {
            {
                auto output = IO::create(wrapper, "result", Kind::regular);
                auto spool = IO::create(wrapper, "tails", Kind::regular);
                auto alignment = IO::alignment(output);
                auto automatic =
                    std::has_single_bit(NumberAccess::raw(alignment)) && alignment <= max_page
                        ? std::max(min_page, alignment)
                        : min_page;
                Writer<IO, Traits> writer(std::move(output), spool,
                                          cmd.options.page.value_or(automatic), stats, cmd.options,
                                          wrapper);
                auto m = writer.run(root);
                loss = std::move(m.losses);
                for (auto &item : m.omissions) {
                    loss.push_back("omitted " + item.name + " (" + item.reason + ")");
                }
            }
            IO::remove(wrapper, "tails", Kind::regular);
        });
    } else {
        auto r = Reader<IO>::open(IO::child(archdir, archname));
        if (cmd.mode == Mode::extract) {
            require(cmd.operands.size() == 1, "extract requires a new destination directory");
            auto destination = cmd.base / cmd.operands.front();
            restore(r, IO::root(parent(destination)), IO::name(destination.filename()), cmd.options,
                    stats, loss);
        } else {
            require(cmd.operands.empty(), "unexpected operands");
            if (cmd.mode == Mode::verify) {
                r.verify();
            } else {
                std::vector<std::string> paths(r.manifest.objects.size());
                std::cout << "./\n";
                for (auto &e : r.manifest.entries) {
                    auto path = paths[e.parent.value] + e.name;
                    auto &obj = r.manifest.objects[e.object.value];
                    if (obj.kind == Kind::directory) {
                        path += "/";
                        paths[e.object.value] = path;
                    }
                    std::cout << display(path);
                    if (cmd.verbose) {
                        std::cout << "  object=" << e.object.value;
                        for (auto &s : obj.streams) {
                            std::cout << "  " << (s.name.empty() ? "bytes" : display(s.name)) << "="
                                      << NumberAccess::raw(s.size);
                        }
                        if (obj.kind == Kind::symlink) {
                            std::cout << " -> " << display(obj.target);
                        }
                    }
                    std::cout << "\n";
                }
            }
            loss = r.manifest.losses;
            for (auto &item : r.manifest.omissions) {
                loss.push_back("omitted " + item.name + " (" + item.reason + ")");
            }
            if (cmd.verbose) {
                std::cerr << "page=" << NumberAccess::raw(r.page)
                          << " units=" << r.manifest.units.size() << "\n";
            }
        }
    }
    if (cmd.verbose && (cmd.mode == Mode::create || cmd.mode == Mode::extract)) {
        std::cerr << "cloned_bytes=" << NumberAccess::raw(stats.cloned)
                  << " copied_payload_bytes=" << NumberAccess::raw(stats.copied) << "\n";
        if (IO::platform() == Platform::apple_fs) {
            std::cerr << "seeded_bytes=" << NumberAccess::raw(stats.seeded)
                      << " clone_back_bytes=" << NumberAccess::raw(stats.clone_back)
                      << " peer_cloned_bytes=" << NumberAccess::raw(stats.peer_cloned) << "\n";
        }
    }
    if (IO::platform() == Platform::windows_fs &&
        (cmd.mode == Mode::create || cmd.mode == Mode::extract)) {
        std::cerr << "installed; Windows namespace durability unconfirmed\n";
    }
    for (auto &item : loss) {
        std::cerr << "fidelity: " << display(item) << "\n";
    }
    return loss.empty() ? 0 : 3;
}

inline int main_args(const std::vector<fs::path> &args) {
    try {
        if (args.size() == 1 && (args[0] == "--help" || args[0] == "-h")) {
            usage(std::cout);
            return 0;
        }
        return run<Native>(parse<Native>(args));
    } catch (const std::exception &e) {
        std::cerr << "cowar: " << e.what() << "\n";
        return 2;
    }
}
} // namespace gyldan::cowar
