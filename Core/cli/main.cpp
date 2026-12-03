#include <CLI/CLI.hpp>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <optional>

#include <termios.h>
#include <unistd.h>

#include "optum/diagnose.hpp"
#include "optum/export.hpp"
#include "optum/frontend.hpp"
#include "optum/frontends/binary.hpp"
#include "optum/audit.hpp"
#include "optum/retention.hpp"
#include "optum/console.hpp"
#include "optum/infer.hpp"
#include "optum/model.hpp"
#include "optum/simplicity.hpp"
#include "optum/plan.hpp"
#include "optum/store.hpp"
#include "optum/generate.hpp"
#include "optum/replay.hpp"
#include "optum/cost.hpp"
#include "optum/proposal.hpp"
#include "optum/answers.hpp"
#include "optum/next.hpp"
#include "optum/person.hpp"
#include "optum/scorecard.hpp"
#include "optum/http.hpp"
#include "optum/activity_log.hpp"
#include "optum/audit_report.hpp"
#include "optum/app.hpp"
#include "optum/detect.hpp"
#include "optum/check_service.hpp"
#include "optum/request_check.hpp"
#include "optum/mcp.hpp"
#include "optum/gate.hpp"
#include "optum/structure.hpp"
#include "optum/access_plan.hpp"
#include "optum/monitors.hpp"
#include "optum/class_request.hpp"
#include "optum/provenance.hpp"
#include "optum/discover.hpp"
#include "optum/ledger.hpp"
#include "optum/link.hpp"
#include "optum/made_by.hpp"
#include "optum/suite.hpp"
#include "optum/serve.hpp"
#include "optum/ir.hpp"
#include "optum/score.hpp"
#include "optum/syntax_tree.hpp"
#include "optum/verify.hpp"
#include "optum/version.hpp"
#include "optum/view.hpp"

namespace {

// Writes `text` to `out_path` (stdout if empty or "-"). Returns 0, or 2 after saying what failed:
// the file can't be created, or the write fails part-way (disk full, quota).
// A password from the terminal without echoing it, or the first line of stdin when it's a pipe.
std::string read_password(const std::string& prompt) {
  std::string pw;
  if (isatty(STDIN_FILENO)) {
    std::cerr << prompt << std::flush;
    termios old{};
    tcgetattr(STDIN_FILENO, &old);
    termios quiet = old;
    quiet.c_lflag &= ~static_cast<tcflag_t>(ECHO);
    tcsetattr(STDIN_FILENO, TCSANOW, &quiet);
    std::getline(std::cin, pw);
    tcsetattr(STDIN_FILENO, TCSANOW, &old);
    std::cerr << "\n";
  } else {
    std::getline(std::cin, pw);
  }
  return pw;
}

// Where the users file lives unless --users says otherwise: $XDG_CONFIG_HOME/optum/users.json, or
// ~/.config/optum/users.json.
std::string default_users_file() {
  if (const char* x = std::getenv("XDG_CONFIG_HOME"); x && *x) return (std::filesystem::path(x) / "optum" / "users.json").string();
  if (const char* h = std::getenv("HOME"); h && *h) return (std::filesystem::path(h) / ".config" / "optum" / "users.json").string();
  return "users.json";
}

// First run at a terminal: no admin yet, so offer to make one rather than stop. (Not at a terminal,
// serve refuses as before: nothing is ever created without a person typing it.)
void first_admin(const std::filesystem::path& file) {
  for (const auto& u : optum::users_list(file))
    if (u.value("role", "") == "admin") return;
  if (!isatty(STDIN_FILENO)) return;
  std::cerr << "No one can sign in yet: make the first admin (stored in " << file.string() << ", passwords hashed).\n"
            << "name [admin]: " << std::flush;
  std::string name;
  std::getline(std::cin, name);
  if (name.empty()) name = "admin";
  for (;;) {
    const std::string pw = read_password("password for " + name + " (12 characters or more): ");
    if (read_password("again: ") != pw) { std::cerr << "they don't match; once more\n"; continue; }
    try {
      optum::users_add(file, name, "admin", pw);
      std::cerr << name << " (admin) -> " << file.string() << "\n";
      return;
    } catch (const std::exception& e) {
      std::cerr << e.what() << "\n";
      if (!std::cin) throw;
    }
  }
}

int write_text(const std::string& text, const std::string& out_path) {
  if (out_path.empty() || out_path == "-") {
    std::cout << text;
    std::cout.flush();
    if (!std::cout) {
      std::cerr << "optum: error writing to stdout\n";
      return 2;
    }
    return 0;
  }
  std::ofstream out(out_path);
  if (!out) {
    std::cerr << "optum: cannot write " << out_path
              << " (does the folder exist, and can you write to it?)\n";
    return 2;
  }
  out << text;
  out.close();  // flushes: a full disk shows up here
  if (!out) {
    std::cerr << "optum: error writing " << out_path << " (disk full?); the file may be incomplete\n";
    return 2;
  }
  return 0;
}

int write_json(const nlohmann::json& j, const std::string& out_path, int indent) {
  return write_text(optum::dump_json(j, indent) + "\n", out_path);
}

std::string shell_quote(const std::string& s) {
  std::string q = "'";
  for (char c : s) q += c == '\'' ? std::string("'\\''") : std::string(1, c);
  return q + "'";
}

// SVG through Graphviz's `dot`, which must be installed.
int write_svg(const std::string& dot, const std::string& out_path) {
  if (std::system("command -v dot > /dev/null 2>&1") != 0) {
    std::cerr << "optum: --format svg needs Graphviz ('dot' not found). Install graphviz, or use "
                 "--format dot and render it elsewhere.\n";
    return 2;
  }
  std::string cmd = "dot -Tsvg";
  if (!out_path.empty() && out_path != "-") cmd += " -o " + shell_quote(out_path);
  FILE* pipe = popen(cmd.c_str(), "w");
  if (!pipe) {
    std::cerr << "optum: cannot run dot\n";
    return 2;
  }
  std::fwrite(dot.data(), 1, dot.size(), pipe);
  const int status = pclose(pipe);
  if (status != 0) {
    std::cerr << "optum: dot failed (status " << status << ")\n";
    return 2;
  }
  return 0;
}

// Options shared by `graph` and `export`: which part of the graph, and in what format.
struct ViewCli {
  std::string format = "json";
  std::string level = "function";
  std::string focus;
  int depth = 1;
  std::vector<std::string> edges;
  bool no_inferred = false;
  std::size_t max_nodes = 0;
};

void add_view_options(CLI::App* cmd, ViewCli& v) {
  cmd->add_option("-f,--format", v.format, "json, dot, svg or mermaid")
      ->check(CLI::IsMember({"json", "dot", "svg", "mermaid"}))
      ->capture_default_str();
  cmd->add_option("--level", v.level, "function, or module to collapse into modules")
      ->check(CLI::IsMember({"function", "module"}))
      ->capture_default_str();
  cmd->add_option("--focus", v.focus, "Only this node (id or unique id ending) and its neighbours");
  cmd->add_option("--depth", v.depth, "With --focus: how many edges away to include")->capture_default_str();
  cmd->add_option("--edges", v.edges, "Only these edge kinds, e.g. --edges calls,reads")->delimiter(',');
  cmd->add_flag("--no-inferred", v.no_inferred, "Leave out inferred (guessed) edges");
  cmd->add_option("--max-nodes", v.max_nodes,
                  "Refuse diagrams larger than this (default 1500 for dot/svg, 300 for mermaid)");
}

// Checked before any analysis runs, so a typo fails at once instead of after a long extraction.
optum::ViewOptions view_options(const ViewCli& v) {
  optum::ViewOptions o;
  o.level = v.level == "module" ? optum::Level::Module : optum::Level::Function;
  o.focus = v.focus;
  o.depth = v.depth;
  o.hide_inferred = v.no_inferred;
  for (const auto& k : v.edges) {
    const auto kind = optum::edge_kind_from_string(k);
    if (!kind) {
      throw optum::IrError("unknown edge kind '" + k +
                           "' in --edges (use: calls, imports, defines, reads, writes, sends_to, triggers)");
    }
    o.edge_kinds.push_back(*kind);
  }
  return o;
}

int emit(const optum::Graph& g, const ViewCli& v, const std::string& out_path, int indent) {
  const optum::ViewOptions o = view_options(v);
  const optum::Graph view = o.is_identity() ? optum::Graph{} : optum::make_view(g, o);
  const optum::Graph& shown = o.is_identity() ? g : view;

  if (v.format == "json") return write_json(optum::to_json(shown), out_path, indent);
  const std::size_t limit = v.max_nodes ? v.max_nodes : v.format == "mermaid" ? 300 : 1500;
  if (shown.nodes().size() > limit) {
    std::cerr << "optum: " << shown.nodes().size() << " nodes is too many for a readable diagram "
              << "(limit " << limit << "). Try --level module, --focus <node>, --edges, "
              << "or raise --max-nodes.\n";
    return 2;
  }
  if (v.format == "mermaid") return write_text(optum::to_mermaid(shown), out_path);
  const std::string dot = optum::to_dot(shown);
  return v.format == "dot" ? write_text(dot, out_path) : write_svg(dot, out_path);
}

// A graph file given on the command line: say what to do if it's missing.
optum::Graph load(const std::string& path) {
  if (!std::filesystem::exists(path)) {
    throw optum::IrError(path + ": no such file (make one with: optum graph <dir> -o " + path + ")");
  }
  return optum::load_graph(path);
}

// Throws a message that says what is missing, before a lower layer gives a vaguer one.
void require_exists(const std::string& path, const char* what) {
  if (!std::filesystem::exists(path)) {
    throw optum::IrError(std::string("no such ") + what + ": " + path);
  }
}

std::vector<std::unique_ptr<optum::Frontend>> make_frontends(const std::vector<std::string>& adapters,
                                                            unsigned threads, int timeout_s,
                                                            const std::string& compile_commands) {
  std::vector<std::unique_ptr<optum::Frontend>> out;
  out.push_back(optum::make_python_frontend(threads));
  out.push_back(optum::make_js_frontend(threads));
  out.push_back(optum::make_c_frontend(threads, compile_commands));
  out.push_back(optum::make_binary_frontend());
  for (const auto& cmd : adapters) {
    out.push_back(optum::make_external_frontend(cmd, std::chrono::seconds(timeout_s)));
  }
  return out;
}

// Runs every frontend (and adapter) over a path and merges the graphs; progress on stderr.
optum::Graph build_graph(const std::string& path, const std::vector<std::string>& adapters, unsigned threads,
                         int adapter_timeout, bool quiet, const std::string& compile_commands) {
  const auto frontends = make_frontends(adapters, threads, adapter_timeout, compile_commands);
  const optum::Discovery d = optum::discover(path);
  optum::Graph g;
  g.source = path;
  for (const auto& fe : frontends) {
    std::vector<std::filesystem::path> mine;
    for (const auto& f : d.files) {
      if (optum::matches_any(fe->info().file_patterns, f)) mine.push_back(f);
    }
    if (mine.empty()) continue;
    const auto start = std::chrono::steady_clock::now();
    optum::Extraction x = fe->extract(d.root, mine);
    const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                        std::chrono::steady_clock::now() - start).count();
    if (!quiet) {
      for (std::size_t pos = 0; pos < x.diagnostics.size();) {
        const auto nl = x.diagnostics.find('\n', pos);
        const auto line = x.diagnostics.substr(pos, nl == std::string::npos ? std::string::npos : nl - pos);
        if (!line.empty()) std::cerr << "[" << fe->info().name << "] " << line << "\n";
        if (nl == std::string::npos) break;
        pos = nl + 1;
      }
      std::cerr << fe->info().name << ": " << x.summary << " -> " << x.graph.nodes().size()
                << " nodes, " << x.graph.edges().size() << " edges in " << ms << " ms\n";
    }
    g.merge(x.graph);
  }
  optum::mark_names_in_binaries(g, d.root, d.files);
  optum::join_routes(g);  // a call to a named host, joined to the app's route with the same path
  if (!quiet && g.nodes().empty()) {
    std::cerr << "optum: nothing to analyse under " << path
              << " (no Python, JS/TS, C or ELF files found); 'optum frontends " << path
              << "' shows what each frontend reads\n";
  }
  if (!quiet && frontends.size() > 1) {
    std::cerr << "merged: " << g.nodes().size() << " nodes, " << g.edges().size() << " edges\n";
  }
  return g;
}

}  // namespace

int main(int argc, char** argv) {
  CLI::App app{"Optum: break software down into one graph (Python, JS/TS, C, x86-64 ELF, plus adapters)"};
  app.set_version_flag("--version", std::string(optum::version()));
  app.require_subcommand(1);
  app.failure_message(CLI::FailureMessage::help);  // on a usage error, show the usage too
  app.footer(
      "Examples:\n"
      "  optum graph src/ -o graph.json                        read a codebase into a graph (JSON)\n"
      "  optum graph src/ --level module -f svg -o map.svg     draw it (SVG needs Graphviz)\n"
      "  optum export graph.json --focus orders -f mermaid     cut a view from a saved graph\n"
      "\n"
      "Run 'optum <command> --help' for a command's options.");

  int indent = 2;
  std::string out_path;

  std::string path;
  ViewCli view;
  auto* graph = app.add_subcommand(
      "graph", "Break a file or directory down into a graph (JSON by default, or a diagram with -f)");
  graph->footer(
      "Examples:\n"
      "  optum graph .                                  every language found, JSON on stdout\n"
      "  optum graph src/ -o graph.json -q              save it quietly\n"
      "  optum graph src/ --level module -f svg -o m.svg\n"
      "  optum graph src/ --focus place_order --edges calls -f mermaid\n"
      "Edge kinds: calls, imports, defines, reads, writes, sends_to, triggers.");
  graph->add_option("path", path, "File or directory to read")->required();
  graph->add_option("-o,--out", out_path, "Output file (default: stdout)");
  graph->add_option("--indent", indent, "JSON indent; -1 for compact")->capture_default_str();
  unsigned threads = 0;
  bool quiet = false;
  graph->add_option("-j,--threads", threads, "Worker threads; 0 = all cores")->capture_default_str();
  graph->add_flag("-q,--quiet", quiet, "Don't print statistics to stderr");
  add_view_options(graph, view);
  std::vector<std::string> adapters;
  int adapter_timeout = 300;
  std::string compile_commands;
  auto add_build_option = [&](CLI::App* cmd) {
    cmd->add_option("--compile-commands", compile_commands,
                    "C: the build's compile_commands.json (-D/-U, -I dirs, forced headers, file list); "
                    "default: the one at the root or in build/; 'none' ignores any");
  };
  add_build_option(graph);
  auto add_adapter_options = [&](CLI::App* cmd) {
    cmd->add_option("--adapter", adapters, "External frontend command (repeatable); see docs/protocol.md");
    cmd->add_option("--adapter-timeout", adapter_timeout, "Seconds an adapter may take per request")
        ->capture_default_str();
  };
  add_adapter_options(graph);

  std::string list_path;
  auto* frontends_cmd = app.add_subcommand("frontends", "List frontends and which files each would read");
  frontends_cmd->footer("Example: optum frontends src/   (shows how many files in src/ each frontend would read)");
  frontends_cmd->add_option("path", list_path, "Optional: show how many files each would read here");
  add_adapter_options(frontends_cmd);

  std::string export_path;
  auto* exp = app.add_subcommand("export", "Turn a saved graph JSON file into a diagram or a smaller graph");
  exp->footer(
      "Examples:\n"
      "  optum export graph.json -o graph.svg                    draw it (needs Graphviz)\n"
      "  optum export graph.json --focus place_order -f mermaid  one function and its neighbours\n"
      "  optum export graph.json -f json --level module -o modules.json");
  exp->add_option("graph", export_path, "Graph JSON file")->required();
  exp->add_option("-o,--out", out_path, "Output file (default: stdout)");
  exp->add_option("--indent", indent, "JSON indent; -1 for compact")->capture_default_str();
  ViewCli export_view;
  export_view.format = "svg";
  add_view_options(exp, export_view);

  std::vector<std::string> check_files;
  auto* check = app.add_subcommand("check", "Validate graph JSON files against the IR format");
  check->footer("Prints \"ok\" per valid file; exits 1 if any file is invalid, naming the exact field.");
  check->add_option("files", check_files, "Graph JSON files")->required();

  std::vector<std::string> merge_files;
  auto* merge = app.add_subcommand("merge", "Merge graph JSON files into one graph (nodes with the same id are joined)");
  merge->footer("Example: optum merge source.json binary.json -o both.json");
  merge->add_option("files", merge_files, "Graph JSON files")->required();
  merge->add_option("-o,--out", out_path, "Output file (default: stdout)");
  merge->add_option("--indent", indent, "JSON indent; -1 for compact")->capture_default_str();

  std::string expected_path, produced_path;
  bool score_json = false;
  double min_precision = 0.0, min_recall = 0.0;
  auto* score = app.add_subcommand("score", "Compare a produced graph against an expected graph");
  score->footer(
      "Example: optum score tests/fixtures/programs/python/basic_calls/expected.json produced.json\n"
      "Exits 1 if edge precision or recall is below --min-precision / --min-recall.");
  score->add_option("expected", expected_path, "Hand-checked expected graph")->required();
  score->add_option("produced", produced_path, "Graph produced by a frontend")->required();
  score->add_flag("--json", score_json, "Print the report as JSON");
  score->add_option("--min-precision", min_precision, "Fail (exit 1) below this edge precision, 0-1");
  score->add_option("--min-recall", min_recall, "Fail (exit 1) below this edge recall, 0-1");

  std::string diag_path, diag_graph, diag_format = "markdown";
  auto* diag = app.add_subcommand("diagnose", "Report waste: overlapping tools, and what the code reaches");
  diag->footer(
      "Examples: optum diagnose repo/ -o report.md\n"
      "          optum diagnose repo/ --adapter \"python3 Core/adapters/n8n/optum_n8n.py\" -f json\n"
      "          optum diagnose --graph graph.json\n"
      "What the report contains: docs/diagnose.md.");
  diag->add_option("path", diag_path, "Directory or file to analyse");
  diag->add_option("--graph", diag_graph, "Diagnose a saved graph (from optum graph) instead of analysing");
  diag->add_option("-f,--format", diag_format, "markdown or json")->check(CLI::IsMember({"markdown", "json"}))->capture_default_str();
  diag->add_option("-o,--out", out_path, "Output file (default: stdout)");
  diag->add_option("-j,--threads", threads, "Worker threads; 0 = all cores");
  add_build_option(diag);
  diag->add_flag("-q,--quiet", quiet, "Don't print progress to stderr");
  add_adapter_options(diag);

  std::string verify_graph, verify_trace;
  bool verify_json = false;
  double verify_min_recall = 0.0;
  auto* verify_cmd = app.add_subcommand("verify", "Check a graph against calls observed at runtime (a trace)");
  verify_cmd->footer(
      "Example: sudo optum-observe --calls-only -- env PYTHONPERFSUPPORT=1 python3 app/main.py > calls.jsonl\n"
      "         python3 Core/observe/lang/python/py_calls_to_trace.py calls.jsonl --root app/ -o trace.json\n"
      "         optum graph app/ -q -o graph.json && optum verify graph.json trace.json\n"
      "Traces come from the observer's calls layer (docs/verify.md). Exits 1 below --min-recall.");
  verify_cmd->add_option("graph", verify_graph, "Graph JSON (from optum graph)")->required();
  verify_cmd->add_option("trace", verify_trace, "Trace JSON (observed calls)")->required();
  verify_cmd->add_flag("--json", verify_json, "Print the report as JSON");
  verify_cmd->add_option("--min-recall", verify_min_recall, "Fail (exit 1) below this recall, 0-1");

  optum::InferOptions infer_opts;
  std::string infer_out;
  std::vector<std::string> infer_tools, infer_clients;
  auto* infer_cmd = app.add_subcommand("infer", "Learn each tool's behaviour from recorded traffic (a spec per tool)");
  infer_cmd->footer(
      "Example: optum infer testco/recordings --n8n testco/company/n8n -o specs/\n"
      "Writes <tool>.spec.json and spec.md per tool, and observed.json (automation flows that never ran).\n"
      "Recordings: JSON lines from the recording proxy (testco/observe); harness calls are left out.");
  infer_cmd->add_option("recordings", infer_opts.recordings, "Folder of <tool>.jsonl recordings")->required();
  infer_cmd->add_option("--n8n", infer_opts.n8n, "Folder of the automation tool's exported flows");
  infer_cmd->add_option("--events", infer_opts.events, "The tools' event feeds, normalised by an adapter (JSON lines): writes a tool makes by itself");
  infer_cmd->add_option("--tool", infer_tools, "Only this tool (repeatable)");
  infer_cmd->add_option("--client", infer_clients, "Only calls made by this client (repeatable)");
  infer_cmd->add_option("-o,--out", infer_out, "Output folder")->required();
  std::string infer_dep;
  std::vector<std::string> infer_withheld;
  infer_cmd->add_option("--deployment", infer_dep, "The deployment file: a system whose terms don't allow observing it is learned nothing from");
  infer_cmd->add_flag("-q,--quiet", quiet, "Don't print the summary to stderr");

  std::string model_contracts;
  std::string model_path, model_recordings, model_n8n, model_deployment, model_format = "markdown", model_check;
  auto* model_cmd = app.add_subcommand("model", "What each component does to which data, and whether it could go");
  model_cmd->footer(
      "Example: optum model testco/company --adapter \"python3 Core/adapters/n8n/optum_n8n.py\" \\\n"
      "           --recordings testco/recordings --n8n testco/company/n8n --deployment testco/deployment.json\n"
      "         optum model --check model.json       which conclusions rest on inputs that changed since\n"
      "         optum model --compare before.json after.json    the simplicity figures, before and after\n"
      "Plan: docs/plans/capabilities.md; the simplicity figures: docs/simplicity.md. Every conclusion lists\n"
      "its evidence and the inputs it rests on.");
  model_cmd->add_option("path", model_path, "The company's code (directory)");
  model_cmd->add_option("--recordings", model_recordings, "Folder of recorded traffic (<tool>.jsonl)");
  model_cmd->add_option("--n8n", model_n8n, "Folder of the automation tool's exported flows");
  model_cmd->add_option("--deployment", model_deployment, "What runs where: systems, hosts, clients (JSON)");
  std::string model_answers;
  model_cmd->add_option("--answers", model_answers, "The company answers file: its confirmed workflow edits shape the processes (docs/answers.md)");
  model_cmd->add_option("--contracts", model_contracts,
                        "Folder of <tool>.json: what each service publishes it offers (operations, kinds of record, fields); "
                        "adds how much of each is used (docs/simplicity.md)");
  model_cmd->add_option("--check", model_check, "A saved model (JSON): list conclusions whose inputs changed");
  std::vector<std::string> model_compare;
  bool model_force = false;
  model_cmd->add_option("--compare", model_compare, "Two saved models (JSON), BEFORE AFTER: each simplicity figure before and after")
      ->expected(2);
  model_cmd->add_flag("--force", model_force, "With --compare: print the figures even when the models aren't comparable");
  model_cmd->add_option("-f,--format", model_format, "markdown (md) or json")->check(CLI::IsMember({"markdown", "md", "json"}))->capture_default_str();
  model_cmd->add_option("-o,--out", out_path, "Output file (default: stdout)");
  model_cmd->add_option("-j,--threads", threads, "Worker threads; 0 = all cores");
  model_cmd->add_flag("-q,--quiet", quiet, "Don't print progress to stderr");
  add_adapter_options(model_cmd);
  add_build_option(model_cmd);

  // optum audit: the hash-chained log and approvals (docs/plans/access-and-permissions.md).
  auto* audit_cmd = app.add_subcommand("audit", "Append to, check, and approve through Optum's hash-chained audit log");
  audit_cmd->require_subcommand(1);
  audit_cmd->footer(
      "Example: optum audit approve log.jsonl --stage stage1 --step switch --by \"Ana\" --by \"Ben\"\n"
      "         optum audit use-approval log.jsonl --stage stage1 --step switch --approvers 2 --actor harness\n"
      "         optum audit verify log.jsonl      (exit 1 and the first broken line if edited)\n"
      "Keep `optum audit head` somewhere else too: the chain can't prove its own end.");
  std::string audit_log, audit_actor, audit_action, audit_subject, audit_detail = "{}", audit_stage, audit_step,
                                                                    audit_checks = "{}";
  std::vector<std::string> audit_by;
  double audit_hours = 24;
  std::size_t audit_min = 1;
  auto* audit_verify_cmd = audit_cmd->add_subcommand("verify", "Check the chain; exit 1 at the first broken line");
  audit_verify_cmd->add_option("log", audit_log, "Audit log (JSON lines)")->required();
  auto* audit_head_cmd = audit_cmd->add_subcommand("head", "Print the last entry's hash (keep a copy elsewhere)");
  audit_head_cmd->add_option("log", audit_log, "Audit log")->required();
  auto* audit_append_cmd = audit_cmd->add_subcommand("append", "Append an entry");
  audit_append_cmd->add_option("log", audit_log, "Audit log")->required();
  audit_append_cmd->add_option("--actor", audit_actor, "Who did it")->required();
  audit_append_cmd->add_option("--action", audit_action, "What they did")->required();
  audit_append_cmd->add_option("--subject", audit_subject, "What it was done to");
  audit_append_cmd->add_option("--detail", audit_detail, "Details (a JSON object)");
  auto* audit_approve_cmd = audit_cmd->add_subcommand("approve", "Approve one step of one stage");
  audit_approve_cmd->add_option("log", audit_log, "Audit log")->required();
  audit_approve_cmd->add_option("--stage", audit_stage, "Stage, e.g. stage1")->required();
  audit_approve_cmd->add_option("--step", audit_step, "Step, e.g. switch or retire")->required();
  audit_approve_cmd->add_option("--by", audit_by, "An approver's name (repeatable; two for regulated systems)")->required();
  audit_approve_cmd->add_option("--checks", audit_checks, "The checks as the approvers saw them (JSON)");
  audit_approve_cmd->add_option("--valid-hours", audit_hours, "How long the approval stands")->capture_default_str();
  std::string audit_reason;
  auto* audit_init_tb_cmd = audit_cmd->add_subcommand("init-test-bench", "Start a new, empty test-bench log (the test company only)");
  audit_init_tb_cmd->add_option("log", audit_log, "A new audit log")->required();
  auto* audit_approve_test_cmd = audit_cmd->add_subcommand(
      "approve-test", "The test bench's automated approval of a step: only in a test-bench log; never people's");
  audit_approve_test_cmd->add_option("log", audit_log, "A test-bench audit log")->required();
  audit_approve_test_cmd->add_option("--stage", audit_stage, "Stage")->required();
  audit_approve_test_cmd->add_option("--step", audit_step, "Step")->required();
  audit_approve_test_cmd->add_option("--reason", audit_reason, "Why the test bench approves it")->required();
  bool audit_accept_tb = false;
  auto* audit_use_cmd = audit_cmd->add_subcommand("use-approval", "Use an approval for a step (exit 1 if there's none)");
  audit_use_cmd->add_flag("--test-bench", audit_accept_tb, "Accept the test bench's approvals (only on a test-bench log)");
  audit_use_cmd->add_option("log", audit_log, "Audit log")->required();
  audit_use_cmd->add_option("--stage", audit_stage, "Stage")->required();
  audit_use_cmd->add_option("--step", audit_step, "Step")->required();
  audit_use_cmd->add_option("--approvers", audit_min, "Distinct approvers needed")->capture_default_str();
  audit_use_cmd->add_option("--actor", audit_actor, "Who runs the step")->required();

  // optum recordings: retention and deletion with proof (docs/plans/access-and-permissions.md, item 5).
  auto* rec_cmd = app.add_subcommand("recordings", "Expire or delete recordings, with proof in the audit log");
  rec_cmd->require_subcommand(1);
  rec_cmd->footer(
      "Example: optum recordings expire testco/recordings --keep-days 30 --audit audit.jsonl\n"
      "         optum recordings delete testco/recordings --audit audit.jsonl --tool accounting\n"
      "         optum recordings verify-deleted testco/recordings --audit audit.jsonl\n"
      "Refuses to run on a broken audit log. Backups and snapshots of the folder are out of its reach.");
  std::string rec_dir, rec_audit, rec_actor = "optum recordings", rec_tool, rec_before, rec_client;
  double rec_keep_days = 0;
  bool rec_dry = false, rec_all = false;
  auto add_rec_common = [&](CLI::App* c) {
    c->add_option("dir", rec_dir, "Folder of <tool>.jsonl recordings")->required();
    c->add_option("--audit", rec_audit, "Audit log (JSON lines, hash-chained)")->required();
  };
  auto* rec_expire_cmd = rec_cmd->add_subcommand("expire", "Remove records older than --keep-days (by their start time)");
  add_rec_common(rec_expire_cmd);
  rec_expire_cmd->add_option("--keep-days", rec_keep_days, "Keep this many days")->required();
  rec_expire_cmd->add_flag("--dry-run", rec_dry, "Report what would go; change nothing");
  rec_expire_cmd->add_option("--actor", rec_actor, "Who runs it (for the audit entry)");
  auto* rec_delete_cmd = rec_cmd->add_subcommand("delete", "Delete records on request");
  add_rec_common(rec_delete_cmd);
  auto* rec_tool_opt = rec_delete_cmd->add_option("--tool", rec_tool, "Every record of this tool");
  auto* rec_before_opt = rec_delete_cmd->add_option("--before", rec_before, "Records started before this ISO time");
  auto* rec_client_opt =
      rec_delete_cmd->add_option("--client", rec_client, "Records of this client (its \"client\" field or User-Agent)");
  auto* rec_all_opt = rec_delete_cmd->add_flag("--all", rec_all, "Every record");
  rec_all_opt->excludes(rec_tool_opt)->excludes(rec_before_opt)->excludes(rec_client_opt);
  rec_delete_cmd->add_flag("--dry-run", rec_dry, "Report what would go; change nothing");
  rec_delete_cmd->add_option("--actor", rec_actor, "Who runs it (for the audit entry)");
  auto* rec_verify_cmd =
      rec_cmd->add_subcommand("verify-deleted", "Check that no removed line has come back (exit 1 if one has)");
  add_rec_common(rec_verify_cmd);
  std::string console_model, console_stage, console_audit;
  auto* console_cmd = app.add_subcommand("console", "One HTML page over a saved model: what could go, capabilities, the workflow, the stage");
  console_cmd->footer(
      "Example: optum model testco/company ... -f json -o model.json\n"
      "         optum console model.json --stage testco/data/stage1/state.json \\\n"
      "           --audit testco/data/stage1/harness-audit.jsonl -o console.html\n"
      "Self-contained: the data is in the page; no server, nothing sent anywhere.");
  console_cmd->add_option("model", console_model, "A model from optum model -f json")->required();
  console_cmd->add_option("--stage", console_stage, "The stage harness's state.json");
  console_cmd->add_option("--audit", console_audit, "An optum audit log");
  std::string console_cost;
  std::vector<std::string> console_replays, console_generated;
  console_cmd->add_option("--cost", console_cost, "A business case (optum cost -f json)");
  console_cmd->add_option("--replay", console_replays, "A replay report (optum replay run -f json; repeatable)");
  console_cmd->add_option("--generated", console_generated, "A generated service's folder (repeatable)");
  console_cmd->add_option("-o,--out", out_path, "Output HTML file (default: stdout)");

  std::string plan_model, plan_recordings, plan_deployment, plan_target, plan_format = "markdown";
  auto* plan_cmd = app.add_subcommand("plan-service", "What a replacement for one component must do, with evidence and questions");
  plan_cmd->footer(
      "Example: optum model testco/company ... -f json -o model.json\n"
      "         optum plan-service --model model.json --recordings testco/recordings \\\n"
      "           --deployment testco/deployment.json --target n8n:orders-to-accounting\n"
      "The plan comes before any code (docs/plans/generator.md): every value's source, with evidence; gaps as questions.");
  plan_cmd->add_option("--model", plan_model, "A model from optum model -f json")->required();
  plan_cmd->add_option("--recordings", plan_recordings, "Folder of recorded traffic")->required();
  plan_cmd->add_option("--deployment", plan_deployment, "What runs where")->required();
  std::vector<std::string> plan_targets;
  std::string plan_capability;
  plan_cmd->add_option("--target", plan_targets, "A component to replace (its id in the model; repeatable: planned as one)");
  plan_cmd->add_option("--capability", plan_capability, "Or a capability in the model: its implementations, planned as one");
  std::string plan_case;
  plan_cmd->add_option("--case", plan_case,
                       "The kind of record one unit of work is about, \"SYSTEM RESOURCE\" (e.g. \"forms records\"); "
                       "default: chosen by evidence, else the model's workflow case");
  plan_cmd->add_option("-f,--format", plan_format, "markdown or json")->check(CLI::IsMember({"markdown", "json"}))->capture_default_str();
  plan_cmd->add_option("-o,--out", out_path, "Output file (default: stdout)");

  // optum store: the function store the generator copies from (docs/plans/generator.md).
  auto* store_cmd = app.add_subcommand("store", "The store of proven functions the generator copies from");
  store_cmd->require_subcommand(1);
  store_cmd->footer(
      "Example: optum store harvest testco/company --store testco/store --recordings testco/recordings\n"
      "         optum store list --store testco/store\n"
      "         optum store verify --store testco/store --code testco/company");
  std::string store_dir, store_code, store_recordings, store_python = "python3";
  auto* store_harvest_cmd = store_cmd->add_subcommand("harvest", "Take the company's duplicated pure helpers into the store, with evidence");
  store_harvest_cmd->add_option("code", store_code, "The company's code (directory)")->required();
  store_harvest_cmd->add_option("--store", store_dir, "The store folder")->required();
  store_harvest_cmd->add_option("--recordings", store_recordings, "Recordings for example inputs (pseudonymised records only)");
  store_harvest_cmd->add_option("--python", store_python, "Python to run examples with")->capture_default_str();
  add_adapter_options(store_harvest_cmd);
  auto* store_list_cmd = store_cmd->add_subcommand("list", "The store's entries, in-house first");
  store_list_cmd->add_option("--store", store_dir, "The store folder")->required();
  auto* store_verify_cmd = store_cmd->add_subcommand("verify", "Re-run every entry's cases; with --code, check its sources haven't changed");
  store_verify_cmd->add_option("--store", store_dir, "The store folder")->required();
  store_verify_cmd->add_option("--code", store_code, "Where the sources live, to re-hash them");
  store_verify_cmd->add_option("--python", store_python, "Python to run cases with")->capture_default_str();

  std::string gen_plan, gen_answers, gen_audit, gen_out;
  std::vector<std::string> gen_stores;
  bool gen_hash = false;
  auto* gen_cmd = app.add_subcommand("generate", "A service from an approved plan and its answers, composed from the function store");
  gen_cmd->footer(
      "Example: optum generate --plan plan.json --hash      the hash two people approve:\n"
      "         optum audit approve LOG --stage plan:<target> --step <hash> --by A --by B\n"
      "         optum generate --plan plan.json --answers answers.json --audit LOG --store Core/store -o out/\n"
      "Refuses without the approval or with an unanswered question (docs/plans/generator.md).");
  gen_cmd->add_option("--plan", gen_plan, "A plan from optum plan-service -f json")->required();
  gen_cmd->add_flag("--hash", gen_hash, "Print the plan's hash (what people approve) and stop");
  gen_cmd->add_option("--answers", gen_answers, "A person's answers to the plan's questions");
  gen_cmd->add_option("--audit", gen_audit, "The audit log holding the plan's approval");
  gen_cmd->add_option("--store", gen_stores, "A function store (repeatable; in-house entries win)");
  gen_cmd->add_option("-o,--out", gen_out, "Where the service goes");
  bool gen_test_bench = false;
  gen_cmd->add_flag("--test-bench", gen_test_bench, "Accept the test bench's approval (the test company only; a test-bench log only)");
  std::string gen_language = "python";
  gen_cmd->add_option("--language", gen_language, "python (default) or js: a Node service (REST and GraphQL systems, an event trigger)")
      ->check(CLI::IsMember({"python", "js"}));

  // optum replay: recorded days through a candidate, against a mirror of the recordings.
  auto* replay_cmd = app.add_subcommand("replay", "Replay recorded days through a candidate service and compare it with the old component");
  replay_cmd->require_subcommand(1);
  replay_cmd->footer(
      "Example: optum replay prepare --model m.json --recordings testco/recordings --deployment testco/deployment.json \\\n"
      "           --plan plan.json -o mirror.json\n"
      "         optum replay run --service testco/generated/orders --mirror mirror.json\n"
      "Nothing is sent to any system: reads come from the recordings, writes are captured.");
  std::string rp_model, rp_recordings, rp_deployment, rp_target, rp_mirror, rp_service, rp_python = "python3", rp_format = "markdown";
  auto* rp_prepare = replay_cmd->add_subcommand("prepare", "Build the mirror for a target from the recordings");
  rp_prepare->add_option("--model", rp_model, "A model from optum model -f json")->required();
  rp_prepare->add_option("--recordings", rp_recordings, "Recorded traffic")->required();
  rp_prepare->add_option("--deployment", rp_deployment, "What runs where")->required();
  std::vector<std::string> rp_targets;
  std::string rp_capability;
  rp_prepare->add_option("--target", rp_targets, "An old component (repeatable)");
  rp_prepare->add_option("--capability", rp_capability, "Or a capability in the model: its implementations");
  std::string rp_case;
  rp_prepare->add_option("--case", rp_case, "The case kind, as for plan-service (default: chosen by evidence)");
  std::string rp_plan;
  rp_prepare->add_option("--plan", rp_plan, "The plan being replayed: its target and case kind (recommended)");
  rp_prepare->add_option("-o,--out", out_path, "The mirror (JSON)");
  auto* rp_run = replay_cmd->add_subcommand("run", "Run a candidate on the mirror and compare, case by case");
  rp_run->add_option("--service", rp_service, "A generated service's folder")->required();
  rp_run->add_option("--mirror", rp_mirror, "The mirror from replay prepare")->required();
  rp_run->add_option("--python", rp_python, "Python to run the service with")->capture_default_str();
  rp_run->add_option("-f,--format", rp_format, "markdown or json")->check(CLI::IsMember({"markdown", "json"}))->capture_default_str();
  rp_run->add_option("-o,--out", out_path, "The report (default: stdout)");

  std::string cost_measurements, cost_inputs, cost_format = "markdown";
  std::string prop_stage, prop_before, prop_after, prop_cost, prop_link_before, prop_link_after, prop_format = "markdown";
  std::vector<std::string> prop_plans, prop_replays, prop_retire, prop_hand_built;
  std::string prop_deployment;
  auto* proposal_cmd = app.add_subcommand("proposal", "A stage's proposed layout of systems, flows and back end, against today's");
  proposal_cmd->footer(
      "Example: optum proposal --stage \"stage 2\" --before before.json --plan leads.plan.json --replay leads.replay.json \\\n"
      "           --retire sheets --retire forms --hand-built \"lists service=py:vip_sheet,py:leads_sync\" -f json -o proposal.json\n"
      "Every number says its basis: measured (an after model), projected (from the plans), replayed, or the cost case's.\n"
      "Optum proposes the layout of systems, flows and back end; the frontend is the developers' (docs/plans/workbench.md).");
  proposal_cmd->add_option("--stage", prop_stage, "The stage, as people call it")->required();
  proposal_cmd->add_option("--before", prop_before, "optum model -f json for the period before the stage")->required();
  proposal_cmd->add_option("--after", prop_after, "optum model -f json for the period after it, once it has run");
  proposal_cmd->add_option("--plan", prop_plans, "optum plan-service -f json, one per generated service (repeatable)");
  proposal_cmd->add_option("--replay", prop_replays, "optum replay run -f json (repeatable)");
  proposal_cmd->add_option("--cost", prop_cost, "optum cost -f json");
  proposal_cmd->add_option("--link-before", prop_link_before, "optum link over the systems' people, before");
  proposal_cmd->add_option("--link-after", prop_link_after, "optum link over the systems' people, after");
  proposal_cmd->add_option("--deployment", prop_deployment, "What runs where: its regulated records are never proposed for merging");
  proposal_cmd->add_option("--retire", prop_retire, "A system the stage retires (repeatable)");
  proposal_cmd->add_option("--hand-built", prop_hand_built, "NAME=COMPONENT[,COMPONENT]: a service built by hand and what it replaces (repeatable)");
  proposal_cmd->add_option("-f,--format", prop_format, "markdown or json")->check(CLI::IsMember({"markdown", "json"}))->capture_default_str();
  proposal_cmd->add_option("-o,--out", out_path, "Output file (default: stdout)");

  std::string person_email, person_phone, person_rules, person_export, person_ids, person_verify, person_format = "markdown", person_country;
  std::vector<std::string> person_sources, person_keys, person_theirs, person_not_theirs;
  auto* person_cmd = app.add_subcommand("person", "A personal data request: one person's records across every tool, the export, and the erasure plan");
  person_cmd->footer(
      "Example: optum person --email a@example.org --source shop.json --source crm.json --rules person-rules.json \\\n"
      "           -f json -o plan.json --export export.json\n"
      "After the erasure: optum person --verify plan.json --email a@example.org --source ... (see docs/person-requests.md)");
  person_cmd->add_option("--email", person_email, "The request's email address");
  person_cmd->add_option("--phone", person_phone, "The request's phone number (with its country code, or --phone-country)");
  person_cmd->add_option("--source", person_sources, "A tool's export: {\"tool\", \"records\"} (repeatable)")->required();
  person_cmd->add_option("--key", person_keys, "TOOL.FIELD=NAMESPACE: a declared id, as optum link (repeatable)");
  person_cmd->add_option("--phone-country", person_country, "Digits of the country code for phones written without one");
  person_cmd->add_option("--rules", person_rules, "The customer's rules per source: delete, anonymise (fields) or keep");
  person_cmd->add_option("--theirs", person_theirs, "TOOL:ID: a record found as 'ask' that a person decided is theirs (repeatable)");
  person_cmd->add_option("--not-theirs", person_not_theirs, "TOOL:ID: a record found as 'ask' that a person decided isn't theirs (repeatable)");
  person_cmd->add_option("--export", person_export, "Write the person's records, whole, here (for the person)");
  person_cmd->add_option("--ids", person_ids, "The plan's tokens for personal ids: written with the plan, read by --verify; "
                         "delete it once the check passes");
  person_cmd->add_option("--verify", person_verify, "Check a plan against the systems' exports after the erasure");
  person_cmd->add_option("-f,--format", person_format, "markdown or json")->check(CLI::IsMember({"markdown", "json"}))->capture_default_str();
  person_cmd->add_option("-o,--out", out_path, "Output file (default: stdout)");

  std::string answers_file;
  auto* answers_cmd = app.add_subcommand("answers", "Check a company answers file: interviews, facts and workflow edits (bridge, join, divide, merge), as declared evidence");
  answers_cmd->add_option("file", answers_file, "The answers file (docs/answers.md)")->required();
  std::string bridges_recordings, bridges_answers, bridges_format = "markdown";
  long long bridges_min_pairs = 3;
  auto* bridges_cmd = app.add_subcommand("bridges", "Where a process leaves the software: workflows joined by a key across systems, with the gap between");
  bridges_cmd->footer("Example: optum bridges --recordings recordings/ --answers company-answers.json (see docs/answers.md)");
  bridges_cmd->add_option("--recordings", bridges_recordings, "The recordings folder")->required();
  bridges_cmd->add_option("--answers", bridges_answers, "The answers file: its workflow edits are checked against the recordings");
  bridges_cmd->add_option("--min-pairs", bridges_min_pairs, "Pairs needed before a candidate is proposed")->capture_default_str();
  bridges_cmd->add_option("-f,--format", bridges_format, "markdown or json")->check(CLI::IsMember({"markdown", "json"}))->capture_default_str();
  bridges_cmd->add_option("-o,--out", out_path, "Output file (default: stdout)");

  std::string next_label = "after the last stage", next_model, next_previous, next_format = "markdown";
  std::vector<std::string> next_plans;
  auto* next_cmd = app.add_subcommand("next", "The loop back: after a stage, the next round of waste, in what it built and what's left");
  next_cmd->footer(
      "Example: optum next --label \"after stage 2\" --model now.json --previous stage2-proposal.json\n"
      "Model the window after the stage with the services the stages built as code (deployment \"runs\" and \"built\"):\n"
      "see docs/loop-back.md.");
  next_cmd->add_option("--label", next_label, "The round, e.g. \"after stage 2\"")->capture_default_str();
  next_cmd->add_option("--model", next_model, "optum model -f json of the window after the stage")->required();
  next_cmd->add_option("--plan", next_plans, "optum plan-service -f json made on the same window (repeatable)");
  next_cmd->add_option("--previous", next_previous, "The last round: an earlier optum next -f json, or the stage's proposal");
  next_cmd->add_option("-f,--format", next_format, "markdown or json")->check(CLI::IsMember({"markdown", "json"}))->capture_default_str();
  next_cmd->add_option("-o,--out", out_path, "Output file (default: stdout)");

  std::string sc_label = "now", sc_model, sc_link, sc_cost, sc_proposal, sc_history, sc_format = "markdown";
  std::vector<std::string> sc_replays, sc_scores;
  bool sc_no_record = false;
  auto* scorecard_cmd = app.add_subcommand("scorecard", "Every number Optum produces, in one place, with its basis and its trend");
  scorecard_cmd->footer(
      "Example: optum scorecard --label \"after stage 2\" --model model.json --link link.json --cost cost.json \\\n"
      "           --replay leads.replay.json --proposal proposal.json --history scorecards.jsonl\n"
      "Every value is copied from its report; with --history, this run is appended and each metric shows its change since the last.");
  scorecard_cmd->add_option("--label", sc_label, "What this scorecard is of (a stage, a date)")->capture_default_str();
  scorecard_cmd->add_option("--model", sc_model, "optum model -f json");
  scorecard_cmd->add_option("--link", sc_link, "optum link over the systems' people");
  scorecard_cmd->add_option("--cost", sc_cost, "optum cost -f json");
  scorecard_cmd->add_option("--replay", sc_replays, "optum replay run -f json (repeatable)");
  scorecard_cmd->add_option("--proposal", sc_proposal, "optum proposal -f json");
  scorecard_cmd->add_option("--score", sc_scores, "NAME=FILE: optum score --json (repeatable)");
  scorecard_cmd->add_option("--history", sc_history, "A JSON-lines file of earlier scorecards: trends from it, this one appended");
  scorecard_cmd->add_flag("--no-record", sc_no_record, "Read the history but don't append this run");
  scorecard_cmd->add_option("-f,--format", sc_format, "markdown or json")->check(CLI::IsMember({"markdown", "json"}))->capture_default_str();
  scorecard_cmd->add_option("-o,--out", out_path, "Output file (default: stdout)");

  auto* cost_cmd = app.add_subcommand("cost", "A stage's business case: owning against the SaaS, every line with its basis");
  cost_cmd->footer(
      "Example: python3 testco/measure_costs.py --orders 8     (measured, on the test company)\n"
      "         optum cost --measurements testco/costs/measurements.json --inputs testco/costs/inputs.json\n"
      "Every number says its basis: measured, estimate, illustrative or assumption (docs/plans/phase3.md, What it costs).");
  cost_cmd->add_option("--measurements", cost_measurements, "What the owned services use (measured)")->required();
  cost_cmd->add_option("--inputs", cost_inputs, "Prices, bills, staff hours, downtime cost: each with its basis")->required();
  cost_cmd->add_option("-f,--format", cost_format, "markdown or json")->check(CLI::IsMember({"markdown", "json"}))->capture_default_str();
  cost_cmd->add_option("-o,--out", out_path, "Output file (default: stdout)");

  std::vector<std::string> link_sources, link_keys;
  std::string link_truth, link_format = "json", link_country;
  bool link_redact = false;
  auto* link_cmd = app.add_subcommand("link", "Link records about the same person across tools' exports, by identity only, with evidence");
  link_cmd->footer(
      "Example: optum link testco/data/{shop,crm,helpdesk,payments}.json -f md\n"
      "         optum link crm.json shop.json --key crm.shop_customer_id=shop -o links.json\n"
      "Only an email address, a phone number with its country code or a declared id links two records; names never do.\n"
      "A key on two records of one tool links nothing; a cluster that would hold two records of one tool is held as a\n"
      "conflict (docs/link.md). --redact replaces key values with HMAC-SHA256 hashes, keyed by $OPTUM_REDACT_KEY\n"
      "(random per run when unset).");
  link_cmd->add_option("sources", link_sources, "Tool exports: {\"tool\": name, \"records\": [...]}")->required();
  link_cmd->add_option("--key", link_keys, "TOOL.FIELD=NAMESPACE: FIELD holds an id of NAMESPACE (a tool's own ids, or a shared name); repeatable");
  link_cmd->add_option("--phone-country", link_country, "Country code (digits) for phone numbers written without one; else they link nothing");
  link_cmd->add_flag("--redact", link_redact, "Key values become short keyed hashes, so the output can be shared");
  link_cmd->add_option("--truth", link_truth, "A ground truth ({\"people\": {id: [{tool, id}]}}) to score against: tests only");
  link_cmd->add_option("-f,--format", link_format, "json or md")->check(CLI::IsMember({"json", "md"}))->capture_default_str();
  link_cmd->add_option("-o,--out", out_path, "Output file (default: stdout)");

  std::string terms_dep;
  auto* terms_cmd = app.add_subcommand("terms", "What each system's terms allow Optum to do: observe, export, probe (unclear counts as forbidden)");
  terms_cmd->footer("Example: optum terms deployment.json\nTerms are recorded per system in the deployment (\"terms\": {\"observe\": \"allowed\", ...}), after the customer's\n"
                    "counsel reads them (docs/plans/ip-clean-room.md). Exits 1 while a system in scope has none recorded.");
  terms_cmd->add_option("deployment", terms_dep, "The deployment file")->required();

  std::string pv_dir, pv_format = "md", pv_audit;
  std::vector<std::string> pv_stores, pv_licences;
  auto* pv_cmd = app.add_subcommand("provenance", "Where each part of a generated service comes from: plan step, evidence, store origin and licence");
  pv_cmd->footer(
      "Example: optum provenance generated/orders --store Core/store -f md\n"
      "Also guards the clean room's wall: free text in the plan or answers that may be a vendor's is flagged (docs/plans/ip-clean-room.md).\n"
      "Exits 1 when there's a finding.");
  pv_cmd->add_option("service", pv_dir, "The generated service's folder")->required();
  pv_cmd->add_option("--store", pv_stores, "A function store (repeatable)");
  pv_cmd->add_option("--allow-licence", pv_licences, "A licence fine for the customer's use (repeatable)");
  pv_cmd->add_option("--audit", pv_audit,
                     "The audit log with the plan's approvals: generate the service again from them and compare it file by file");
  pv_cmd->add_option("-f,--format", pv_format, "json or md")->check(CLI::IsMember({"json", "md"}))->capture_default_str();
  pv_cmd->add_option("-o,--out", out_path, "Output file (default: stdout)");

  std::string mcp_answers, mcp_recordings, mcp_audit, mcp_actor;
  auto* mcp_cmd = app.add_subcommand("mcp", "The Workshop's MCP servers (stdio): the set-up session's workflow-edit tools");
  auto* mcp_setup_cmd = mcp_cmd->add_subcommand("setup", "Set-up session: bridge, join, divide, merge (proposed edits to the answers file) and preview");
  mcp_setup_cmd->footer(
      "Example (an MCP client's server command): optum mcp setup --answers company-answers.json --recordings recordings/ --audit audit.jsonl --as \"Optum engineer\"\n"
      "Edits are written as proposed; a person confirms them in the file. Every call goes in the audit chain (docs/answers.md).");
  mcp_setup_cmd->add_option("--answers", mcp_answers, "The company answers file (created if missing)")->required();
  mcp_setup_cmd->add_option("--recordings", mcp_recordings, "The recordings folder")->required();
  mcp_setup_cmd->add_option("--audit", mcp_audit, "The audit chain every tool call is appended to")->required();
  mcp_setup_cmd->add_option("--as", mcp_actor, "Who the session is for, by role (in the audit entries)")->required();
  std::string mcp_stack, mcp_branch = "polish/session", mcp_test;
  std::vector<std::string> mcp_stores;
  auto* mcp_polish_cmd = mcp_cmd->add_subcommand("polish", "Polish session on a stack: files, read, gate, test, write (to a working branch), changes");
  mcp_polish_cmd->footer(
      "Example: optum mcp polish --stack stack/ --branch polish/2026-12-02 --test \"python3 -m pytest -q\" --audit audit.jsonl --as \"Optum engineer\"\n"
      "Writes only to the working branch, each change committed with its reason; never secrets, the access policy, plan.json or\n"
      "answers.json. Approving, merging and pushing are a person's (docs/plans/polish-layer.md).");
  mcp_polish_cmd->add_option("--stack", mcp_stack, "The stack: a git repository with no uncommitted changes")->required();
  mcp_polish_cmd->add_option("--branch", mcp_branch, "The working branch (made from HEAD if missing)")->capture_default_str();
  mcp_polish_cmd->add_option("--test", mcp_test, "The stack's test command, run in the stack (no shell)");
  mcp_polish_cmd->add_option("--store", mcp_stores, "A function store, for provenance's origins and licences (repeatable)");
  mcp_polish_cmd->add_option("--audit", mcp_audit, "The audit chain every tool call is appended to")->required();
  mcp_polish_cmd->add_option("--as", mcp_actor, "Who the session is for, by role")->required();
  mcp_cmd->require_subcommand(1);

  std::string fsv_name, fsv_lang = "python", fsv_why, fsv_out;
  std::vector<std::string> fsv_systems;
  auto* fsv_cmd = app.add_subcommand("feature-service", "The template for a service no recorded workflow has: platform standards and hooks, checked by optum gate");
  fsv_cmd->footer(
      "Example: optum feature-service monthly-report --why \"a monthly sales report for the owner\" --system shop=SHOP_URL -o services/monthly-report\n"
      "Built by people and priced as an attached service (docs/plans/polish-layer.md §4).");
  fsv_cmd->add_option("name", fsv_name, "The service's name (lower-case, digits, - and _)")->required();
  fsv_cmd->add_option("--language", fsv_lang, "python or js")->check(CLI::IsMember({"python", "js"}))->capture_default_str();
  fsv_cmd->add_option("--why", fsv_why, "What it's for: the request, as optum class-request classed it");
  fsv_cmd->add_option("--system", fsv_systems, "A kept system it calls: NAME=ADDRESS_SETTING (repeatable)");
  fsv_cmd->add_option("-o,--out", fsv_out, "A new folder for it")->required();

  std::string cr_request, cr_model, cr_format = "md";
  std::vector<std::string> cr_services;
  auto* cr_cmd = app.add_subcommand("class-request", "Class a change the customer asks for: a change to an existing step, or a feature service, with the evidence");
  cr_cmd->footer(
      "Example: optum class-request \"add the customer's phone number to the invoice\" --model model.json --service generated/orders\n"
      "Shown to the customer with the workflows searched, never decided silently (docs/plans/polish-layer.md §4).");
  cr_cmd->add_option("request", cr_request, "The change asked for, in the customer's words")->required();
  cr_cmd->add_option("--model", cr_model, "optum model -f json: its workflows");
  cr_cmd->add_option("--service", cr_services, "A generated service: its plan's steps and fields (repeatable)");
  cr_cmd->add_option("-f,--format", cr_format, "json or md")->check(CLI::IsMember({"json", "md"}))->capture_default_str();
  cr_cmd->add_option("-o,--out", out_path, "Output file (default: stdout)");

  std::string mon_specs, mon_format = "md";
  std::vector<std::string> mon_services;
  auto* mon_cmd = app.add_subcommand("monitors", "Proposed monitors for generated services, each threshold with its evidence");
  mon_cmd->footer(
      "Example: optum monitors --service testco/generated/orders --specs out/ -f prometheus -o rules.yml\n"
      "A proposal: the customer chooses which to run and owns the alerts (docs/plans/services-for-teams.md).");
  mon_cmd->add_option("--service", mon_services, "A generated service (repeatable)")->required();
  mon_cmd->add_option("--specs", mon_specs, "optum infer's output folder: the recorded error rates and durations");
  mon_cmd->add_option("-f,--format", mon_format, "md, json or prometheus")->check(CLI::IsMember({"md", "json", "prometheus"}))->capture_default_str();
  mon_cmd->add_option("-o,--out", out_path, "Output file (default: stdout)");

  std::string ap_dep, ap_stage, ap_format = "md";
  std::vector<std::string> ap_services;
  auto* ap_cmd = app.add_subcommand("access-plan", "The access Optum asks for, per phase, from the deployment and the stage's services (a proposal)");
  ap_cmd->footer(
      "Example: optum access-plan testco/deployment.json --service testco/generated/orders --stage \"stage 2\"\n"
      "A proposal for the company's security team to review and apply in their own tools: Optum creates no identity\n"
      "(docs/plans/access-and-permissions.md).");
  ap_cmd->add_option("deployment", ap_dep, "The deployment file")->required();
  ap_cmd->add_option("--service", ap_services, "A generated service of the stage (plan.json, answers.json) (repeatable)");
  ap_cmd->add_option("--stage", ap_stage, "The stage's name, for the title");
  ap_cmd->add_option("-f,--format", ap_format, "json or md")->check(CLI::IsMember({"json", "md"}))->capture_default_str();
  ap_cmd->add_option("-o,--out", out_path, "Output file (default: stdout)");

  std::string st_before, st_after, st_format = "md";
  auto* st_cmd = app.add_subcommand("structure", "The structure check: two versions of code equal apart from names and places (renames, moves)");
  st_cmd->footer(
      "Example: optum structure before/ after/   (folders, or graph JSON from optum graph)\n"
      "Exits 1 on a behaviour change: then the replay must agree before the change is approved (docs/plans/polish-layer.md).");
  st_cmd->add_option("before", st_before, "The code before (a folder or a graph JSON file)")->required();
  st_cmd->add_option("after", st_after, "The code after")->required();
  st_cmd->add_option("-f,--format", st_format, "json or md")->check(CLI::IsMember({"json", "md"}))->capture_default_str();
  st_cmd->add_option("-o,--out", out_path, "Output file (default: stdout)");

  std::string gate_dir, gate_replay, gate_format = "md", gate_audit;
  std::vector<std::string> gate_stores, gate_licences, gate_modules;
  auto* gate_cmd = app.add_subcommand("gate", "The gate as one command: plan, contracts, standards, secrets, security, syntax, provenance, replay");
  gate_cmd->footer(
      "Example: optum gate generated/sync --store Core/store --replay replay-report.json\n"
      "Exits 1 when a check fails: the service goes back to Optum with the failure named (docs/plans/polish-layer.md §1).");
  gate_cmd->add_option("service", gate_dir, "The generated service's folder")->required();
  gate_cmd->add_option("--store", gate_stores, "A function store (repeatable)");
  gate_cmd->add_option("--allow-licence", gate_licences, "A licence fine for the customer's use (repeatable)");
  gate_cmd->add_option("--allow", gate_modules, "A module to allow (repeatable)");
  gate_cmd->add_option("--replay", gate_replay, "optum replay run's report (-f json)");
  gate_cmd->add_option("--audit", gate_audit, "The audit log with the plan's approvals: provenance generates the service again and compares it");
  gate_cmd->add_option("-f,--format", gate_format, "json or md")->check(CLI::IsMember({"json", "md"}))->capture_default_str();
  gate_cmd->add_option("-o,--out", out_path, "Output file (default: stdout)");

  std::string rq_spec, rq_openapi, rq_format = "md";
  auto* rq_cmd = app.add_subcommand("check-requests", "Request-side contract check: the requests the company sends, against a vendor's new API version");
  rq_cmd->footer(
      "Example: optum check-requests out/stripe.spec.json --openapi stripe-2026-11-18.json\n"
      "Offline: the learned spec's body fields and query keys against the version's OpenAPI description. Reports operations gone,\n"
      "fields the version doesn't take, and parameters it now requires. Exits 1 on any (docs/notes/saas-profiles/stripe.md).");
  rq_cmd->add_option("spec", rq_spec, "optum infer's <tool>.spec.json")->required();
  rq_cmd->add_option("--openapi", rq_openapi, "The vendor's OpenAPI 3 description (JSON) of the version to move to")->required();
  rq_cmd->add_option("-f,--format", rq_format, "json or md")->check(CLI::IsMember({"json", "md"}))->capture_default_str();
  rq_cmd->add_option("-o,--out", out_path, "Output file (default: stdout)");

  std::string cs_dir, cs_format = "md";
  std::vector<std::string> cs_allow;
  auto* cs_cmd = app.add_subcommand("check-service", "The gate's security check on a service's source: secrets, dangerous calls, dependencies");
  cs_cmd->footer(
      "Example: optum check-service generated/orders -f md\n"
      "Python and JavaScript. Exits 1 on any finding. optum generate runs it on what it writes (docs/plans/end-goal-gaps.md, gap 6).");
  cs_cmd->add_option("dir", cs_dir, "The service's folder")->required();
  cs_cmd->add_option("--allow", cs_allow, "A module to allow beyond the standard library and the store's (repeatable)");
  cs_cmd->add_option("-f,--format", cs_format, "json or md")->check(CLI::IsMember({"json", "md"}))->capture_default_str();
  cs_cmd->add_option("-o,--out", out_path, "Output file (default: stdout)");

  optum::AppOptions app_opt;
  std::string app_data, app_catalog;
  std::vector<std::string> app_history, app_dirs;
  bool app_no_open = false;
  auto* app_cmd = app.add_subcommand("app", "Optum Audit in your browser: find the software you pay for, choose what counts, get your report");
  app_cmd->footer(
      "Example: optum app\n"
      "Opens your browser at a page served by this computer only (127.0.0.1). It reads your browser history and installed apps\n"
      "here, asks you which tools to include, and makes your report, the brief for your AI and the applications log. Nothing is sent anywhere.");
  app_cmd->add_option("--port", app_opt.port, "The port to listen on (default: any free one)");
  app_cmd->add_flag("--no-open", app_no_open, "Don't open the browser; just print the address");
  app_cmd->add_option("--data", app_data, "Where to keep your choices, statements and reports (default: your user data folder)");
  app_cmd->add_option("--catalog", app_catalog, "A vendor catalog instead of the one built in");
  app_cmd->add_option("--history", app_history, "Tests: browser history files instead of the usual places")->group("");
  app_cmd->add_option("--apps-dir", app_dirs, "Tests: .desktop folders instead of the usual places")->group("");
  app_cmd->add_option("--as-of", app_opt.as_of, "Tests: YYYY-MM-DD as today")->group("");

  std::string dt_catalog, dt_format = "md", dt_as_of;
  std::vector<std::string> dt_history, dt_app_dirs;
  int dt_days = 90;
  bool dt_no_browsers = false, dt_no_apps = false;
  auto* dt_cmd = app.add_subcommand("detect", "The software this computer's person uses: browser history and installed apps, read here, sent nowhere");
  dt_cmd->footer(
      "Example: optum detect --catalog Core/catalog/vendors.json -f json -o detected.json\n"
      "Reads Chrome, Chromium, Brave, Edge, Vivaldi and Firefox history (a copy, deleted after; hosts and times only) and the\n"
      "installed apps, and matches them to the catalog. Sites that aren't a known tool are counted, never kept.");
  dt_cmd->add_option("--catalog", dt_catalog, "The vendor catalog (Core/catalog/vendors.json)")->required();
  dt_cmd->add_option("--history", dt_history, "A browser history file to read instead of the usual places (History or places.sqlite; repeatable)");
  dt_cmd->add_option("--apps-dir", dt_app_dirs, "A folder of .desktop files to read instead of the usual places (repeatable)");
  dt_cmd->add_flag("--no-browsers", dt_no_browsers, "Don't read browser history");
  dt_cmd->add_flag("--no-apps", dt_no_apps, "Don't read the installed apps");
  dt_cmd->add_option("--days", dt_days, "How far back to read history (default 90)");
  dt_cmd->add_option("--as-of", dt_as_of, "YYYY-MM-DD: the window's last day (default today)");
  dt_cmd->add_option("-f,--format", dt_format, "json or md")->check(CLI::IsMember({"json", "md"}))->capture_default_str();
  dt_cmd->add_option("-o,--out", out_path, "Output file (default: stdout)");

  std::string ar_discovery, ar_model, ar_ledger, ar_company, ar_format = "md", ar_recordings, ar_deployment;
  std::vector<std::string> ar_sign_ins;
  int ar_days = 90;
  auto* ar_cmd = app.add_subcommand("audit-report", "Optum Audit as one document: tools, seats, usage, overlap, renewals, stages and their savings");
  ar_cmd->footer(
      "Example: optum discover ... -f json -o discovery.json && optum audit-report --discovery discovery.json --model model.json -f md\n"
      "Stages, cheapest to act on first: right-size seats, cancel what isn't used, consolidate tools doing the same job, retire the glue\n"
      "that could go. Every figure names its basis (docs/plans/end-goal-gaps.md, gap 4).");
  ar_cmd->add_option("--discovery", ar_discovery, "optum discover -f json")->required();
  ar_cmd->add_option("--model", ar_model, "optum model -f json (usage, overlap, glue)");
  ar_cmd->add_option("--ledger", ar_ledger, "optum ledger -f json (baselines from invoices)");
  ar_cmd->add_option("--company", ar_company, "The company's name, for the title");
  ar_cmd->add_option("--renewals-days", ar_days, "Renewals within this many days (default 90)");
  ar_cmd->add_option("--recordings", ar_recordings, "With -f ai: recordings for the activity logs attached beside the brief (needs --deployment: its terms)");
  ar_cmd->add_option("--deployment", ar_deployment, "The deployment, whose terms decide which recordings may be read");
  ar_cmd->add_option("--sign-ins", ar_sign_ins, "With -f ai: sign-in exports for the applications log (repeatable)");
  ar_cmd->add_option("-f,--format", ar_format, "json, md (for the person) or ai (the brief for their own AI: build your own software, save money)")
      ->check(CLI::IsMember({"json", "md", "ai"}))
      ->capture_default_str();
  ar_cmd->add_option("-o,--out", out_path, "Output file (default: stdout)");

  std::vector<std::string> disc_sign_ins, disc_expenses, disc_hosts;
  std::string disc_catalog = "Core/catalog/vendors.json", disc_seats, disc_people, disc_dep, disc_as_of, disc_format = "md", disc_detected;
  int disc_days = 30;
  auto* disc_cmd = app.add_subcommand("discover", "The SaaS a company pays for and uses, declared or not: cost, renewals, users, unused seats");
  disc_cmd->footer(
      "Example: optum discover --sign-ins okta.jsonl --expenses card.csv --hosts destinations.json --seats seats.json --deployment deployment.json\n"
      "Sign-ins (app, user, time; team), expenses (merchant, amount, date), the egress host list, seat counts: any of them. Vendors come\n"
      "from the catalog (--catalog). People are counted, never named (docs/plans/end-goal-gaps.md, gap 2).");
  disc_cmd->add_option("--catalog", disc_catalog, "The vendor catalog")->capture_default_str();
  disc_cmd->add_option("--sign-ins", disc_sign_ins, "Sign-in logs (Okta, Entra, Google exports; CSV or JSON lines); repeatable");
  disc_cmd->add_option("--expenses", disc_expenses, "Expense or card exports (CSV or JSON lines); repeatable");
  disc_cmd->add_option("--hosts", disc_hosts, "Egress hosts: one per line, or the observer's destinations.json; repeatable");
  disc_cmd->add_option("--seats", disc_seats, "Seats paid per tool (JSON: {\"Slack\": {\"paid\": 40, \"basis\": \"admin API\"}})");
  disc_cmd->add_option("--people", disc_people, "Each user's team (JSON: {\"user\": \"team\"}): users counted by team");
  disc_cmd->add_option("--deployment", disc_dep, "The deployment file: what is declared");
  disc_cmd->add_option("--detected", disc_detected, "optum detect -f json: the tools found on this computer (their use, and installed apps)");
  disc_cmd->add_option("--as-of", disc_as_of, "YYYY-MM-DD: today, for activity and renewals (default: the latest date seen)");
  disc_cmd->add_option("--active-days", disc_days, "A user is active if seen within this many days (default 30)");
  disc_cmd->add_option("-f,--format", disc_format, "json or md")->check(CLI::IsMember({"json", "md"}))->capture_default_str();
  disc_cmd->add_option("-o,--out", out_path, "Output file (default: stdout)");

  std::vector<std::string> ledger_invoices;
  std::string ledger_dep, ledger_costs, ledger_pricing, ledger_from, ledger_to, ledger_format = "md";
  int ledger_months = 6;
  auto* ledger_cmd = app.add_subcommand("ledger", "The savings ledger: from real invoices, what was paid before against now, per tool retired");
  ledger_cmd->footer(
      "Example: optum ledger --invoices finance/2026.csv --deployment deployment.json --optum-costs optum-costs.json -f md\n"
      "Invoices: an accounting export (CSV with a header, or JSON lines): vendor, invoice, date, period_start, period_end, amount,\n"
      "currency (their usual names too). A system's \"vendor\" (else its name) matches; \"retired\" marks it gone. Each retired tool's\n"
      "baseline is its average bill before it went; every figure names its invoices. --pricing prices the subscription from\n"
      "complexity and size, capped below the old bill (docs/plans/end-goal-gaps.md, gap 3).");
  ledger_cmd->add_option("--invoices", ledger_invoices, "Invoice exports (CSV or JSON lines); repeatable")->required();
  ledger_cmd->add_option("--deployment", ledger_dep, "The deployment file (systems, their vendor and retired date)")->required();
  ledger_cmd->add_option("--optum-costs", ledger_costs, "Optum's own monthly costs, each with its basis (JSON)");
  ledger_cmd->add_option("--pricing", ledger_pricing, "The pricing rule and the measures it prices (JSON)");
  ledger_cmd->add_option("--from", ledger_from, "First month shown, YYYY-MM");
  ledger_cmd->add_option("--to", ledger_to, "Last month shown, YYYY-MM");
  ledger_cmd->add_option("--baseline-months", ledger_months, "Months before retirement a baseline averages (default 6)");
  ledger_cmd->add_option("-f,--format", ledger_format, "json or md")->check(CLI::IsMember({"json", "md"}))->capture_default_str();
  ledger_cmd->add_option("-o,--out", out_path, "Output file (default: stdout)");

  optum::MadeByOptions mb_opts;
  std::string mb_events, mb_ir;
  int mb_php_build = -1;
  auto* made_by_cmd = app.add_subcommand("made-by", "Who made each request: the observer's made-by events into edges from functions to what they reached");
  made_by_cmd->footer(
      "Example: sudo optum-observe --made-by-only --comm python3 --comm node --node $(command -v node) > events.jsonl\n"
      "         optum made-by events.jsonl --root app/ --graph graph.json -o edges.json --ir observed.json\n"
      "         optum merge graph.json observed.json -o merged.json\n"
      "Edges: function -> http:/sql: (sends_to, reads, writes), endpoint -> its handler (triggers). Node functions are named\n"
      "from V8's code log (--v8-logs: node --log-code --logfile=DIR/v8-%p.log) and the static graph (--graph).");
  made_by_cmd->add_option("events", mb_events, "optum-observe's JSON lines (made_by.* events)")->required();
  made_by_cmd->add_option("--root", mb_opts.root, "The program's own code")->required();
  made_by_cmd->add_option("--v8-logs", mb_opts.v8_logs, "Node: a directory of V8 code logs, v8-<pid>.log");
  made_by_cmd->add_option("--graph", mb_opts.graph, "The static graph of the same code (names JavaScript functions, n8n steps)");
  made_by_cmd->add_option("--deployment", mb_opts.deployment, "Names a server by its port when its Host header wasn't captured");
  made_by_cmd->add_option("--n8n", mb_opts.n8n, "PID=EVENTLOG: an n8n process and its event log (its n8n.node.* lines); repeatable");
  made_by_cmd->add_option("--php-build", mb_php_build, "PHP: only the processes of this build (the order of optum-observe's --php, from 0)");
  made_by_cmd->add_option("--php-dispatcher", mb_opts.php_dispatchers, "PHP: a router's dispatch frame, Class::method (the company's own); repeatable");
  made_by_cmd->add_option("--clock", mb_opts.clock, "Wall clock minus the observer's monotonic clock, in seconds (n8n)");
  made_by_cmd->add_option("--ir", mb_ir, "Also write the edges as an Optum graph, to merge with the static one");
  made_by_cmd->add_option("-o,--out", out_path, "Output file (default: stdout)");

  std::string suite_model, suite_recordings, suite_out;
  auto* suite_cmd = app.add_subcommand("suite", "The builder's suite: what the person building the screens needs, from what Optum learned");
  suite_cmd->footer(
      "Example: optum suite --model model.json --recordings testco/recordings -o suite/\n"
      "Writes index.html (what's used, entities, lifecycles, never used), openapi.json, types.ts, and a mock back end\n"
      "(mock_server.py over data.json: pseudonymised records, the learned lifecycles enforced).");
  suite_cmd->add_option("--model", suite_model, "A model from optum model -f json")->required();
  suite_cmd->add_option("--recordings", suite_recordings, "Recorded traffic")->required();
  suite_cmd->add_option("-o,--out", suite_out, "The suite's folder")->required();

  optum::ServeOptions serve_opt;
  auto* serve_cmd = app.add_subcommand("serve", "The builder's suite as a web app: sign-in, the suite, the mock back end, hot reload");
  serve_cmd->footer(
      "Example: optum serve --model demo/model.json --recordings demo/recordings (or just ./suite from the repo)\n"
      "Listens on 127.0.0.1 only: open http://127.0.0.1:8400/ (the downloadable app), or reach it through a\n"
      "Cloudflare Tunnel (the web app; docs/serve.md). The first run at a terminal asks for an admin; more: optum users add NAME [--role admin]");
  serve_cmd->add_option("--model", serve_opt.model, "A model from optum model -f json")->required();
  serve_cmd->add_option("--recordings", serve_opt.recordings, "Recorded traffic (watched: a change rebuilds the suite)")->required();
  serve_opt.users = default_users_file();
  serve_cmd->add_option("--users", serve_opt.users, "The users file (optum users add)")->capture_default_str();
  serve_cmd->add_option("--port", serve_opt.port, "The port on 127.0.0.1 (0: any free one)")->capture_default_str();
  serve_cmd->add_option("--dev-template", serve_opt.dev_template,
                        "Read the page template from this file on every build and watch it (front-end work)");
  serve_cmd->add_flag("--secure-cookies", serve_opt.secure_cookies, "Mark cookies Secure: when it's reached over https (the tunnel)");
  serve_cmd->add_option("--session-hours", serve_opt.session_hours, "How long a sign-in lasts")->capture_default_str();

  std::string users_file = default_users_file(), users_name, users_role = "viewer";
  auto* users_cmd = app.add_subcommand("users", "Who may sign in to optum serve");
  users_cmd->require_subcommand(1);
  auto* users_add = users_cmd->add_subcommand("add", "Add a user, or set an existing one's role and password (asked for, never an argument)");
  users_add->add_option("name", users_name, "The user name")->required();
  users_add->add_option("--role", users_role, "admin or viewer")->capture_default_str();
  auto* users_rm = users_cmd->add_subcommand("remove", "Remove a user");
  users_rm->add_option("name", users_name, "The user name")->required();
  auto* users_ls = users_cmd->add_subcommand("list", "The users and their roles");
  for (auto* c : {users_add, users_rm, users_ls}) c->add_option("--users", users_file, "The users file")->capture_default_str();

  std::string disasm_path;
  auto* disasm_cmd = app.add_subcommand("disasm", "Research aid: an ELF binary's functions and instructions, as JSON");
  disasm_cmd->add_option("binary", disasm_path, "x86-64 ELF executable or shared library")->required();
  disasm_cmd->add_option("-o,--out", out_path, "Output file (default: stdout)");

  std::string tree_path;
  auto* tree_cmd = app.add_subcommand("syntax-tree", "Developer aid: print a file's tree-sitter syntax tree");
  tree_cmd->add_option("file", tree_path, ".py, .js, .ts, .tsx, .c or .h file")->required();

  CLI11_PARSE(app, argc, argv);

  try {
    if (*graph) {
      if (!std::filesystem::exists(path)) {
        std::cerr << "optum: no such file or directory: " << path << " (check the path)\n";
        return 2;
      }
      view_options(view);  // fail on a bad --edges before the (possibly long) analysis
      const optum::Graph g = build_graph(path, adapters, threads, adapter_timeout, quiet, compile_commands);
      return emit(g, view, out_path, indent);
    }
    if (*infer_cmd) {
      infer_opts.tools.insert(infer_tools.begin(), infer_tools.end());
      infer_opts.clients.insert(infer_clients.begin(), infer_clients.end());
      if (!infer_opts.n8n.empty()) require_exists(infer_opts.n8n.string(), "folder");
      if (!infer_dep.empty()) {
        std::ifstream din(infer_dep);
        if (!din) throw optum::IrError(infer_dep + ": cannot open");
        infer_opts.deployment = nlohmann::json::parse(din);
        infer_opts.withheld = &infer_withheld;
      }
      const auto r = optum::infer(infer_opts);
      for (const auto& w : infer_withheld)
        std::cerr << "optum infer: " << w << "'s recordings withheld: its terms don't allow observing it (docs/plans/ip-clean-room.md)\n";
      std::filesystem::create_directories(infer_out);
      const std::filesystem::path out(infer_out);
      for (const auto& [tool, spec] : r.specs) write_text(spec.dump(1) + "\n", (out / (tool + ".spec.json")).string());
      write_text(r.observed.dump(1) + "\n", (out / "observed.json").string());
      write_text(r.markdown, (out / "spec.md").string());
      if (!quiet) {
        std::cerr << r.specs.size() << " tools, " << r.calls << " calls -> " << infer_out << "; "
                  << r.observed["findings"].size() << " observed finding(s)\n";
      }
      return 0;
    }
    if (*model_cmd) {
      if (!model_compare.empty()) {
        auto load = [](const std::string& file) {
          std::ifstream in(file);
          if (!in) throw optum::IrError(file + ": cannot open");
          try {
            return nlohmann::ordered_json::parse(in);
          } catch (const nlohmann::json::exception& e) {
            throw optum::IrError(file + ": invalid JSON: " + e.what());
          }
        };
        const auto c = optum::compare_models(load(model_compare[0]), load(model_compare[1]));
        for (const auto& p : c["problems"]) std::cerr << "optum: NOT COMPARABLE: " << p.get<std::string>() << "\n";
        for (const auto& w : c["warnings"]) std::cerr << "optum: WARNING: " << w.get<std::string>() << "\n";
        if (!c["comparable"].get<bool>() && !model_force) {
          std::cerr << "optum: the two models can't be compared as they are (--force prints the figures anyway)\n";
          return 1;
        }
        if (model_format == "json") return write_text(c.dump(indent) + "\n", out_path);
        return write_text(optum::comparison_markdown(c), out_path);
      }
      if (!model_check.empty()) {
        std::ifstream in(model_check);
        if (!in) throw optum::IrError(model_check + ": cannot open");
        const auto r = optum::check_model(nlohmann::ordered_json::parse(in), std::filesystem::current_path());
        std::cout << r.dump(indent) << "\n";
        return r["stale"].empty() ? 0 : 1;
      }
      if (model_path.empty() || model_deployment.empty()) {
        std::cerr << "optum: model needs the code's directory and --deployment (or --check with a saved model)\n";
        return 2;
      }
      require_exists(model_path, "directory");
      require_exists(model_deployment, "file");
      if (!model_recordings.empty()) require_exists(model_recordings, "folder");
      const optum::Graph g = build_graph(model_path, adapters, threads, adapter_timeout, true, compile_commands);
      const optum::Diagnosis d = optum::diagnose(g, model_path);
      optum::ModelInputs mi;
      mi.graph = &g;
      mi.diagnosis = &d;
      mi.source_root = model_path;
      mi.recordings = model_recordings;
      mi.n8n = model_n8n;
      mi.deployment = model_deployment;
      if (!model_answers.empty()) {
        require_exists(model_answers, "file");
        mi.answers = model_answers;
      }
      mi.contracts = model_contracts;
      const auto m = optum::build_model(mi);
      if (model_format == "json") return write_text(m.dump(indent) + "\n", out_path);
      return write_text(optum::model_markdown(m), out_path);
    }
    if (*rec_cmd) {
      if (*rec_verify_cmd) {
        const auto r = optum::recordings_verify_deleted(rec_dir, rec_audit);
        for (const auto& p : r.problems) std::cerr << "PRESENT/INCONSISTENT: " << p << "\n";
        std::cout << rec_dir << ": " << (r.ok ? "ok" : "FAILED") << ", " << r.entries << " deletion entries, "
                  << r.hashes_checked << " removed lines checked\n";
        return r.ok ? 0 : 1;
      }
      optum::RetentionSelector sel;
      const bool expiring = rec_expire_cmd->parsed();
      if (expiring) sel.keep_days = rec_keep_days;
      if (!rec_tool.empty()) sel.tool = rec_tool;
      if (!rec_before.empty()) sel.before = rec_before;
      if (!rec_client.empty()) sel.client = rec_client;
      sel.all = rec_all;
      const auto rep = optum::recordings_apply(rec_dir, rec_audit, expiring ? "recordings.expire" : "recordings.delete",
                                               sel, rec_dry, rec_actor);
      for (const auto& f : rep["files"])
        std::cout << f["file"].get<std::string>() << ": " << f["removed"] << " removed, " << f["kept"] << " kept ("
                  << f["kept_untimed"] << " without a parseable time)\n";
      std::cout << (rec_dry ? "dry run, nothing changed: " : "") << rep["total_removed"] << " records removed";
      if (rep.contains("audit_entry"))
        std::cout << "; audit entry " << rep["audit_entry"]["seq"] << ", hash "
                  << rep["audit_entry"]["hash"].get<std::string>();
      std::cout << "\n";
      return 0;
    }
    if (*audit_cmd) {
      auto parse_obj = [](const std::string& text, const char* what) {
        try {
          return nlohmann::json::parse(text);
        } catch (const nlohmann::json::exception&) {
          throw optum::IrError(std::string(what) + ": not valid JSON");
        }
      };
      if (*audit_verify_cmd) {
        const auto c = optum::audit_verify(audit_log);
        if (c.ok) std::cout << audit_log << ": ok, " << c.entries << " entries, head " << c.head << "\n";
        else std::cerr << audit_log << ": BROKEN at " << c.problem << "\n";
        return c.ok ? 0 : 1;
      }
      if (*audit_head_cmd) {
        const auto c = optum::audit_verify(audit_log);
        if (!c.ok) {
          std::cerr << audit_log << ": BROKEN at " << c.problem << "\n";
          return 1;
        }
        std::cout << c.head << "\n";
        return 0;
      }
      if (*audit_append_cmd) {
        std::cout << optum::audit_append(audit_log, audit_actor, audit_action, audit_subject,
                                         parse_obj(audit_detail, "--detail")).dump() << "\n";
        return 0;
      }
      if (*audit_approve_cmd) {
        std::cout << optum::audit_approve(audit_log, audit_stage, audit_step, audit_by, parse_obj(audit_checks, "--checks"),
                                          audit_hours).dump() << "\n";
        return 0;
      }
      if (*audit_init_tb_cmd) {
        optum::audit_init_test_bench(audit_log);
        std::cout << audit_log << ": a test-bench log (approvals in it may be the test bench's, not people's)\n";
        return 0;
      }
      if (*audit_approve_test_cmd) {
        std::cout << optum::audit_approve_test(audit_log, audit_stage, audit_step, audit_reason).dump() << "\n";
        return 0;
      }
      if (*audit_use_cmd) {
        const auto r = optum::audit_use_approval(audit_log, audit_stage, audit_step, audit_min, audit_actor, "", audit_accept_tb);
        (r.granted ? std::cout : std::cerr) << (r.granted ? "approved: " : "not approved: ") << r.reason << "\n";
        return r.granted ? 0 : 1;
      }
    }
    if (*console_cmd) {
      std::ifstream in(console_model);
      if (!in) throw optum::IrError(console_model + ": cannot open");
      optum::ConsoleInputs ci;
      try {
        ci.model = nlohmann::ordered_json::parse(in);
      } catch (const nlohmann::json::exception& e) {
        throw optum::IrError(console_model + ": invalid JSON: " + e.what());
      }
      if (!console_stage.empty()) require_exists(console_stage, "file");
      if (!console_audit.empty()) require_exists(console_audit, "file");
      ci.stage_state = console_stage;
      ci.audit_log = console_audit;
      ci.cost = console_cost;
      for (const auto& r : console_replays) ci.replays.emplace_back(r);
      for (const auto& g : console_generated) ci.generated.emplace_back(g);
      return write_text(optum::console_page(ci), out_path);
    }
    if (*plan_cmd) {
      std::ifstream min(plan_model);
      if (!min) throw optum::IrError(plan_model + ": cannot open");
      optum::PlanInputs pi;
      pi.model = nlohmann::ordered_json::parse(min);
      pi.recordings = plan_recordings;
      pi.deployment = plan_deployment;
      pi.targets = plan_targets;
      pi.capability = plan_capability;
      pi.case_kind = plan_case;
      const auto plan = optum::plan_service(pi);
      if (plan_format == "json") return write_text(plan.dump(indent) + "\n", out_path);
      return write_text(optum::plan_markdown(plan), out_path);
    }
    if (*store_cmd) {
      if (*store_harvest_cmd) {
        require_exists(store_code, "directory");
        const optum::Graph g = build_graph(store_code, adapters, threads, adapter_timeout, true, compile_commands);
        const optum::Diagnosis d = optum::diagnose(g, store_code);
        optum::HarvestInputs hi;
        hi.graph = &g;
        hi.diagnosis = &d;
        hi.source_root = store_code;
        hi.recordings = store_recordings;
        hi.store = store_dir;
        hi.python = store_python;
        std::cout << optum::store_harvest(hi).dump(indent) << "\n";
        return 0;
      }
      if (*store_list_cmd) {
        for (const auto& e : optum::store_list(store_dir)) {
          std::cout << e["name"].get<std::string>() << "  [" << e["origin"].get<std::string>() << "]  "
                    << e["sources"].size() << " source(s), " << e["cases"].dump() << " cases  " << e["signature"].get<std::string>() << "\n";
        }
        return 0;
      }
      if (*store_verify_cmd) {
        const auto r = optum::store_verify(store_dir, store_code, store_python);
        for (const auto& e : r["entries"]) {
          std::cout << (e["ok"].get<bool>() ? "ok    " : "FAIL  ") << e["name"].get<std::string>() << ": " << e["cases_ok"].dump() << "/"
                    << e["cases"].dump() << " cases";
          for (const auto& s : e["stale_sources"]) std::cout << "; " << s.get<std::string>();
          std::cout << "\n";
        }
        return r["ok"].get<bool>() ? 0 : 1;
      }
    }
    if (*gen_cmd) {
      std::ifstream pin(gen_plan);
      if (!pin) throw optum::IrError(gen_plan + ": cannot open");
      optum::GenerateInputs gi;
      gi.plan = nlohmann::ordered_json::parse(pin);
      if (gen_hash) {
        std::cout << optum::plan_hash(gi.plan) << "\n";
        return 0;
      }
      if (gen_answers.empty() || gen_audit.empty() || gen_out.empty() || gen_stores.empty()) {
        std::cerr << "optum: generate needs --answers, --audit, --store and -o (or --hash)\n";
        return 2;
      }
      std::ifstream ain(gen_answers);
      if (!ain) throw optum::IrError(gen_answers + ": cannot open");
      gi.answers = nlohmann::json::parse(ain);
      gi.audit_log = gen_audit;
      for (const auto& s : gen_stores) gi.stores.emplace_back(s);
      gi.out = gen_out;
      gi.test_bench = gen_test_bench;
      gi.language = gen_language;
      std::cout << optum::generate_service(gi).dump(indent) << "\n";
      return 0;
    }
    if (*replay_cmd) {
      if (*rp_prepare) {
        std::ifstream mi(rp_model);
        if (!mi) throw optum::IrError(rp_model + ": cannot open");
        optum::PlanInputs pi;
        pi.model = nlohmann::ordered_json::parse(mi);
        pi.recordings = rp_recordings;
        pi.deployment = rp_deployment;
        pi.targets = rp_targets;
        pi.capability = rp_capability;
        pi.case_kind = rp_case;
        if (!rp_plan.empty()) {
          std::ifstream pl(rp_plan);
          if (!pl) throw optum::IrError(rp_plan + ": cannot open");
          optum::replay_follow_plan(pi, nlohmann::ordered_json::parse(pl));
        } else if (rp_case.empty()) {
          std::cerr << "replay prepare: no --plan or --case: the case kind is chosen by evidence, and may not be the plan's\n";
        }
        return write_text(optum::replay_prepare(pi).dump() + "\n", out_path);
      }
      if (*rp_run) {
        std::ifstream mi(rp_mirror);
        if (!mi) throw optum::IrError(rp_mirror + ": cannot open");
        const auto mirror = nlohmann::ordered_json::parse(mi);
        const auto calls = optum::replay_run(rp_service, rp_mirror, rp_python);
        const auto report = optum::replay_compare(mirror, calls);
        if (rp_format == "json") write_text(report.dump(indent) + "\n", out_path);
        else write_text(optum::replay_markdown(report), out_path);
        return report["summary"]["differs"].get<long long>() == 0 ? 0 : 1;
      }
    }
    if (*proposal_cmd) {
      auto load = [](const std::string& file) {
        std::ifstream in(file);
        if (!in) throw optum::IrError(file + ": cannot open");
        try {
          return nlohmann::ordered_json::parse(in);
        } catch (const nlohmann::json::exception& e) {
          throw optum::IrError(file + ": invalid JSON: " + e.what());
        }
      };
      optum::ProposalInputs pin;
      pin.stage = prop_stage;
      pin.before = load(prop_before);
      if (!prop_after.empty()) pin.after = load(prop_after);
      for (const auto& f : prop_plans) pin.plans.push_back(load(f));
      for (const auto& f : prop_replays) pin.replays.push_back(load(f));
      if (!prop_cost.empty()) pin.cost = load(prop_cost);
      if (!prop_link_before.empty()) pin.link_before = load(prop_link_before);
      if (!prop_link_after.empty()) pin.link_after = load(prop_link_after);
      pin.retire = prop_retire;
      if (!prop_deployment.empty()) pin.deployment = load(prop_deployment);
      for (const auto& h : prop_hand_built) {
        const auto eq = h.find('=');
        if (eq == std::string::npos || eq == 0) throw optum::IrError("--hand-built: NAME=COMPONENT[,COMPONENT], got " + h);
        optum::HandBuilt hb{h.substr(0, eq), {}};
        std::string rest = h.substr(eq + 1);
        for (std::size_t start = 0; start <= rest.size();) {
          const auto end = std::min(rest.find(',', start), rest.size());
          if (end > start) hb.replaces.push_back(rest.substr(start, end - start));
          start = end + 1;
        }
        pin.hand_built.push_back(hb);
      }
      const auto r = optum::build_proposal(pin);
      if (prop_format == "json") return write_text(r.dump(indent) + "\n", out_path);
      return write_text(optum::proposal_markdown(r), out_path);
    }
    if (*answers_cmd || *bridges_cmd) {
      auto load = [](const std::string& file) {
        std::ifstream in(file);
        if (!in) throw optum::IrError(file + ": cannot open");
        try {
          return nlohmann::json::parse(in);
        } catch (const nlohmann::json::exception& e) {
          throw optum::IrError(file + ": invalid JSON: " + e.what());
        }
      };
      if (*answers_cmd) {
        const auto a = load(answers_file);
        for (const auto& w : optum::check_answers(a)) std::cerr << "warning: " << w << "\n";
        std::cout << answers_file << ": ok (" << a.value("interviews", nlohmann::json::array()).size() << " interviews, "
                  << a.value("facts", nlohmann::json::array()).size() << " facts, "
                  << a.value("workflow_edits", nlohmann::json::array()).size() << " workflow edits)\n";
        return 0;
      }
      optum::BridgeOptions bo;
      bo.recordings = bridges_recordings;
      bo.min_pairs = bridges_min_pairs;
      if (!bridges_answers.empty()) bo.answers = load(bridges_answers);
      const auto r = optum::find_bridges(bo);
      if (bridges_format == "json") return write_text(r.dump(indent) + "\n", out_path);
      return write_text(optum::bridges_markdown(r), out_path);
    }
    if (*person_cmd) {
      auto load = [](const std::string& file) {
        std::ifstream in(file);
        if (!in) throw optum::IrError(file + ": cannot open");
        try {
          return nlohmann::json::parse(in);
        } catch (const nlohmann::json::exception& e) {
          throw optum::IrError(file + ": invalid JSON: " + e.what());
        }
      };
      optum::PersonInputs pi;
      pi.email = person_email;
      pi.phone = person_phone;
      for (const auto& f : person_sources) pi.sources.push_back({f, load(f)});
      for (const auto& k : person_keys) pi.link.keys.push_back(optum::parse_link_key(k));
      pi.link.phone_country = person_country;
      for (const auto& r : person_theirs) pi.decided[r] = true;
      for (const auto& r : person_not_theirs) pi.decided[r] = false;
      if (!person_rules.empty()) pi.rules = load(person_rules);
      if (!person_verify.empty()) {
        const auto check = optum::verify_person_request(nlohmann::ordered_json(load(person_verify)), pi,
                                                        person_ids.empty() ? nlohmann::ordered_json::object()
                                                                           : nlohmann::ordered_json(load(person_ids)));
        const int rc = check["ok"].get<bool>() ? 0 : 1;
        if (person_format == "json") write_text(check.dump(indent) + "\n", out_path);
        else write_text(optum::person_verify_markdown(check), out_path);
        return rc;
      }
      if (person_rules.empty()) throw optum::IrError("person: give --rules (or --verify PLAN)");
      const auto res = optum::build_person_request(pi);
      if (!person_export.empty()) write_text(res.exported.dump(indent) + "\n", person_export);
      if (!res.ids["ids"].empty()) {
        if (person_ids.empty())
          throw optum::IrError("person: some of the person's records have personal ids (an email as a key): give --ids FILE "
                               "for the plan's tokens (kept until the check passes, then deleted)");
        write_text(res.ids.dump(indent) + "\n", person_ids);
      }
      if (person_format == "json") return write_text(res.plan.dump(indent) + "\n", out_path);
      return write_text(optum::person_plan_markdown(res.plan), out_path);
    }
    if (*next_cmd) {
      auto load = [](const std::string& file) {
        std::ifstream in(file);
        if (!in) throw optum::IrError(file + ": cannot open");
        try {
          return nlohmann::ordered_json::parse(in);
        } catch (const nlohmann::json::exception& e) {
          throw optum::IrError(file + ": invalid JSON: " + e.what());
        }
      };
      optum::NextInputs ni;
      ni.label = next_label;
      ni.model = load(next_model);
      for (const auto& f : next_plans) ni.plans.push_back(load(f));
      if (!next_previous.empty()) ni.previous = load(next_previous);
      const auto r = optum::build_next_round(ni);
      if (next_format == "json") return write_text(r.dump(indent) + "\n", out_path);
      return write_text(optum::next_round_markdown(r), out_path);
    }
    if (*scorecard_cmd) {
      auto load = [](const std::string& file) {
        std::ifstream in(file);
        if (!in) throw optum::IrError(file + ": cannot open");
        try {
          return nlohmann::ordered_json::parse(in);
        } catch (const nlohmann::json::exception& e) {
          throw optum::IrError(file + ": invalid JSON: " + e.what());
        }
      };
      optum::ScorecardInputs sci;
      sci.label = sc_label;
      if (!sc_model.empty()) sci.model = load(sc_model);
      if (!sc_link.empty()) sci.link = load(sc_link);
      if (!sc_cost.empty()) sci.cost = load(sc_cost);
      if (!sc_proposal.empty()) sci.proposal = load(sc_proposal);
      for (const auto& f : sc_replays) sci.replays.push_back(load(f));
      for (const auto& s : sc_scores) {
        const auto eq = s.find('=');
        if (eq == std::string::npos || eq == 0) throw optum::IrError("--score: NAME=FILE, got " + s);
        sci.scores.emplace_back(s.substr(0, eq), load(s.substr(eq + 1)));
      }
      if (!sc_history.empty() && std::filesystem::exists(sc_history)) {
        std::ifstream hin(sc_history);
        std::string line;
        for (int n = 1; std::getline(hin, line); ++n) {
          if (line.empty()) continue;
          try {
            sci.history.push_back(nlohmann::ordered_json::parse(line));
          } catch (const nlohmann::json::exception& e) {
            throw optum::IrError(sc_history + ":" + std::to_string(n) + ": invalid JSON: " + e.what());
          }
        }
      }
      auto card = optum::build_scorecard(sci);
      if (!sc_history.empty() && !sc_no_record) {
        auto stamped = card;
        stamped["recorded_at"] = [] {
          const auto t = std::chrono::system_clock::to_time_t(std::chrono::system_clock::now());
          char buf[32];
          std::strftime(buf, sizeof buf, "%Y-%m-%dT%H:%M:%SZ", std::gmtime(&t));
          return std::string(buf);
        }();
        std::ofstream hout(sc_history, std::ios::app);
        hout << stamped.dump() << "\n";
        if (!hout) throw optum::IrError(sc_history + ": cannot append");
      }
      if (sc_format == "json") return write_text(card.dump(indent) + "\n", out_path);
      return write_text(optum::scorecard_markdown(card), out_path);
    }
    if (*cost_cmd) {
      std::ifstream mi(cost_measurements), ii(cost_inputs);
      if (!mi) throw optum::IrError(cost_measurements + ": cannot open");
      if (!ii) throw optum::IrError(cost_inputs + ": cannot open");
      const auto r = optum::cost_case(nlohmann::json::parse(mi), nlohmann::json::parse(ii));
      if (cost_format == "json") return write_text(r.dump(indent) + "\n", out_path);
      return write_text(optum::cost_markdown(r), out_path);
    }
    if (*terms_cmd) {
      std::ifstream din(terms_dep);
      if (!din) throw optum::IrError(terms_dep + ": cannot open");
      const nlohmann::json dep = nlohmann::json::parse(din);
      bool missing = false;
      std::cout << "| System | Observe | Export | Probe |\n|---|---|---|---|\n";
      const nlohmann::json systems = dep.value("systems", nlohmann::json::object());
      for (const auto& [name, sys] : systems.items()) {
        if (sys.contains("retired")) continue;
        std::cout << "| " << name;
        for (const char* use : {"observe", "export", "probe"}) {
          const std::string t = optum::terms_for(dep, name, use);
          missing = missing || t == "not recorded";
          std::cout << " | " << t;
        }
        std::cout << " |\n";
      }
      if (missing) std::cout << "\nSome systems have no terms recorded: read them (with the customer's counsel) before observing.\n";
      return missing ? 1 : 0;
    }
    if (*pv_cmd) {
      optum::ProvenanceInputs pi;
      pi.service = pv_dir;
      for (const auto& st : pv_stores) pi.stores.push_back(st);
      pi.allowed_licences = pv_licences;
      pi.audit_log = pv_audit;
      const auto r = optum::provenance(pi);
      const int rc = write_text(pv_format == "json" ? r.dump(1) + "\n" : optum::provenance_markdown(r), out_path);
      return rc ? rc : (r["findings"].empty() ? 0 : 1);
    }
    if (*mcp_polish_cmd) {
      require_exists(mcp_stack, "folder");
      if (!mcp_audit.empty()) {
        // The session writes the stack: its own audit chain can't be in it.
        const std::string root = std::filesystem::weakly_canonical(mcp_stack).generic_string() + "/";
        if (std::filesystem::weakly_canonical(mcp_audit).generic_string().rfind(root, 0) == 0) {
          std::cerr << "optum mcp polish: the audit log is inside the stack, where the session could rewrite it: keep it outside\n";
          return 2;
        }
      }
      optum::McpServer server;
      server.name = "optum-polish";
      optum::McpPolishOptions po{mcp_stack, mcp_branch, mcp_test, mcp_actor, {mcp_stores.begin(), mcp_stores.end()}, {}};
      po.build_graph = [&](const std::filesystem::path& p) { return build_graph(p.string(), adapters, threads, adapter_timeout, true, compile_commands); };
      server.tools = optum::mcp_polish_tools(po);
      server.audit_log = mcp_audit;
      server.actor = mcp_actor;
      server.subject = mcp_stack + " @ " + mcp_branch;
      optum::mcp_serve(server, std::cin, std::cout);
      return 0;
    }
    if (*mcp_setup_cmd) {
      require_exists(mcp_recordings, "folder");
      optum::McpServer server;
      server.name = "optum-setup";
      server.tools = optum::mcp_setup_tools({mcp_answers, mcp_recordings});
      server.audit_log = mcp_audit;
      server.actor = mcp_actor;
      server.subject = mcp_answers;
      optum::mcp_serve(server, std::cin, std::cout);
      return 0;
    }
    if (*fsv_cmd) {
      optum::FeatureServiceInputs fi;
      fi.name = fsv_name;
      fi.language = fsv_lang;
      fi.why = fsv_why;
      fi.out = fsv_out;
      for (const auto& x : fsv_systems) {
        const auto eq = x.find('=');
        if (eq == std::string::npos) throw optum::IrError("--system: NAME=ADDRESS_SETTING, not \"" + x + "\"");
        fi.systems.emplace_back(x.substr(0, eq), x.substr(eq + 1));
      }
      std::cout << optum::feature_service(fi).dump(1) << "\n";
      return 0;
    }
    if (*cr_cmd) {
      optum::ClassRequestInputs ci;
      ci.request = cr_request;
      if (!cr_model.empty()) {
        std::ifstream mf(cr_model);
        if (!mf) throw optum::IrError(cr_model + ": cannot open");
        ci.model = nlohmann::json::parse(mf);
      } else {
        ci.model = nlohmann::json::object();
      }
      for (const auto& sv : cr_services) {
        require_exists(sv, "folder");
        ci.services.push_back(sv);
      }
      const auto r = optum::class_request(ci);
      return write_text(cr_format == "json" ? r.dump(1) + "\n" : optum::class_request_markdown(r), out_path);
    }
    if (*mon_cmd) {
      optum::MonitorsInputs mi;
      for (const auto& sv : mon_services) {
        require_exists(sv, "folder");
        mi.services.push_back(sv);
      }
      if (!mon_specs.empty()) require_exists(mon_specs, "folder");
      mi.specs = mon_specs;
      const auto r = optum::monitors(mi);
      return write_text(mon_format == "json" ? r.dump(1) + "\n" : mon_format == "prometheus" ? optum::monitors_prometheus(r) : optum::monitors_markdown(r), out_path);
    }
    if (*ap_cmd) {
      std::ifstream df(ap_dep);
      if (!df) throw optum::IrError(ap_dep + ": cannot open");
      optum::AccessPlanInputs ai;
      ai.deployment = nlohmann::json::parse(df);
      for (const auto& sv : ap_services) {
        require_exists(sv, "folder");
        ai.services.push_back(sv);
      }
      ai.stage = ap_stage;
      const auto r = optum::access_plan(ai);
      return write_text(ap_format == "json" ? r.dump(1) + "\n" : optum::access_plan_markdown(r), out_path);
    }
    if (*st_cmd) {
      auto load_any = [&](const std::string& p) {
        if (std::filesystem::is_directory(p)) return build_graph(p, adapters, threads, adapter_timeout, true, compile_commands);
        require_exists(p, "file");
        return optum::load_graph(p);
      };
      const auto r = optum::structure_diff(load_any(st_before), load_any(st_after));
      const int rc = write_text(st_format == "json" ? r.dump(1) + "\n" : optum::structure_markdown(r), out_path);
      return rc ? rc : (r["same"].get<bool>() ? 0 : 1);
    }
    if (*gate_cmd) {
      require_exists(gate_dir, "folder");
      optum::GateInputs gi;
      gi.service = gate_dir;
      gi.stores = {gate_stores.begin(), gate_stores.end()};
      gi.allowed_licences = gate_licences;
      gi.allowed_modules = gate_modules;
      gi.replay_report = gate_replay;
      gi.audit_log = gate_audit;
      const auto r = optum::gate(gi);
      const int rc = write_text(gate_format == "json" ? r.dump(1) + "\n" : optum::gate_markdown(r), out_path);
      return rc ? rc : (r["passed"].get<bool>() ? 0 : 1);
    }
    if (*rq_cmd) {
      std::ifstream sf(rq_spec), of(rq_openapi);
      if (!sf) throw optum::IrError(rq_spec + ": cannot open");
      if (!of) throw optum::IrError(rq_openapi + ": cannot open");
      optum::RequestCheckInputs ri;
      ri.spec = nlohmann::json::parse(sf);
      ri.openapi = nlohmann::json::parse(of);
      ri.tool = ri.spec.value("tool", std::filesystem::path(rq_spec).stem().stem().string());
      const auto r = optum::check_requests(ri);
      const int rc = write_text(rq_format == "json" ? r.dump(1) + "\n" : optum::check_requests_markdown(r), out_path);
      return rc ? rc : (r["passed"].get<bool>() ? 0 : 1);
    }
    if (*cs_cmd) {
      optum::CheckServiceInputs ci;
      ci.dir = cs_dir;
      ci.allowed_modules = cs_allow;
      const auto r = optum::check_service(ci);
      const int rc = write_text(cs_format == "json" ? r.dump(1) + "\n" : optum::check_service_markdown(r), out_path);
      return rc ? rc : (r["passed"].get<bool>() ? 0 : 1);
    }
    if (*app_cmd) {
      app_opt.open_browser = !app_no_open;
      app_opt.data = app_data;
      app_opt.catalog = app_catalog;
      for (const auto& h : app_history) app_opt.history_files.push_back(h);
      for (const auto& a : app_dirs) app_opt.app_dirs.push_back(a);
      return optum::run_app(app_opt);
    }
    if (*dt_cmd) {
      std::ifstream cf(dt_catalog);
      if (!cf) throw optum::IrError(dt_catalog + ": cannot open");
      optum::DetectInputs di;
      di.catalog = nlohmann::json::parse(cf);
      di.browsers = !dt_no_browsers, di.apps = !dt_no_apps;
      for (const auto& h : dt_history) di.history_files.push_back(h);
      for (const auto& a : dt_app_dirs) di.app_dirs.push_back(a);
      di.as_of = dt_as_of, di.days = dt_days;
      const auto r = optum::detect(di);
      return write_text(dt_format == "json" ? r.dump(1) + "\n" : optum::detect_markdown(r), out_path);
    }
    if (*ar_cmd) {
      auto read = [](const std::string& f) {
        std::ifstream in(f);
        if (!in) throw optum::IrError(f + ": cannot open");
        return nlohmann::json::parse(in);
      };
      optum::AuditReportInputs ai;
      ai.discovery = read(ar_discovery);
      if (!ar_model.empty()) ai.model = read(ar_model);
      if (!ar_ledger.empty()) ai.ledger = read(ar_ledger);
      ai.company = ar_company, ai.renewals_days = ar_days;
      // -f ai attaches two activity logs beside the brief (apps.csv and calls.csv); the brief points to them.
      optum::ActivityLogs logs;
      std::filesystem::path apps_file, calls_file;
      std::map<std::string, std::vector<nlohmann::json>> by_tool;
      if (ar_format == "ai" && (!ar_recordings.empty() || !ar_sign_ins.empty())) {
        if (out_path.empty()) {
          std::cerr << "optum audit-report: the activity logs go beside the brief: give -o\n";
          return 2;
        }
        optum::ActivityLogInputs li;
        std::vector<std::string> withheld;
        if (!ar_recordings.empty()) {
          if (ar_deployment.empty()) {
            std::cerr << "optum audit-report: --recordings needs --deployment: its terms decide what may be read\n";
            return 2;
          }
          optum::InferOptions io;
          io.recordings = ar_recordings;
          io.deployment = read(ar_deployment);
          io.withheld = &withheld;
          if (io.deployment.contains("systems") && io.deployment["systems"].is_object())
            for (const auto& [name, sys] : io.deployment["systems"].items())
              if (sys.is_object() && sys.contains("vendor") && sys["vendor"].is_string()) li.names[name] = sys["vendor"].get<std::string>();
          by_tool = optum::load_recordings(io);
          li.by_tool = &by_tool;
        }
        for (const auto& f : ar_sign_ins) li.sign_ins.push_back(f);
        logs = optum::activity_logs(li);
        const std::filesystem::path p(out_path);
        apps_file = p.parent_path() / (p.stem().string() + ".apps.csv");
        calls_file = p.parent_path() / (p.stem().string() + ".calls.csv");
        ai.logs = nlohmann::json::object();
        ai.logs["apps"] = {{"file", apps_file.filename().string()}, {"rows", logs.apps_rows}};
        if (li.by_tool) ai.logs["calls"] = {{"file", calls_file.filename().string()}, {"rows", logs.calls_rows}};
        for (const auto& w : withheld) std::cerr << "optum audit-report: " << w << ": its terms don't allow observing it: left out of the logs\n";
      }
      const auto r = optum::audit_report(ai);
      if (!apps_file.empty()) {
        std::ofstream(apps_file, std::ios::binary) << logs.apps_csv;
        if (r["logs"].contains("calls")) std::ofstream(calls_file, std::ios::binary) << logs.calls_csv;
      }
      if (ar_format == "json") return write_text(r.dump(1) + "\n", out_path);
      if (ar_format == "ai") return write_text(optum::audit_handoff_markdown(r), out_path);
      return write_text(optum::audit_report_markdown(r), out_path);
    }
    if (*disc_cmd) {
      auto read = [](const std::string& f) {
        std::ifstream in(f);
        if (!in) throw optum::IrError(f + ": cannot open");
        return nlohmann::json::parse(in);
      };
      optum::DiscoverInputs di;
      di.catalog = read(disc_catalog);
      for (const auto& f : disc_sign_ins) di.sign_ins.push_back(f);
      for (const auto& f : disc_expenses) di.expenses.push_back(f);
      for (const auto& f : disc_hosts) di.hosts.push_back(f);
      if (!disc_seats.empty()) di.seats = read(disc_seats);
      if (!disc_people.empty()) di.people = read(disc_people);
      if (!disc_dep.empty()) di.deployment = read(disc_dep);
      if (!disc_detected.empty()) di.detected = read(disc_detected);
      di.as_of = disc_as_of, di.active_days = disc_days;
      const auto r = optum::discover(di);
      if (disc_format == "json") return write_text(r.dump(1) + "\n", out_path);
      return write_text(optum::discover_markdown(r), out_path);
    }
    if (*ledger_cmd) {
      auto read = [](const std::string& f) {
        std::ifstream in(f);
        if (!in) throw optum::IrError(f + ": cannot open");
        return nlohmann::json::parse(in);
      };
      optum::LedgerInputs li;
      for (const auto& f : ledger_invoices) li.invoices.push_back(f);
      li.deployment = read(ledger_dep);
      if (!ledger_costs.empty()) li.optum_costs = read(ledger_costs);
      if (!ledger_pricing.empty()) li.pricing = read(ledger_pricing);
      li.from = ledger_from, li.to = ledger_to, li.baseline_months = ledger_months;
      const auto r = optum::build_ledger(li);
      if (ledger_format == "json") return write_text(r.dump(1) + "\n", out_path);
      return write_text(optum::ledger_markdown(r), out_path);
    }
    if (*made_by_cmd) {
      std::ifstream in(mb_events);
      if (!in) throw optum::IrError(mb_events + ": cannot open");
      if (mb_php_build >= 0) mb_opts.php_build = mb_php_build;
      const auto r = optum::made_by(in, mb_opts);
      if (!mb_ir.empty()) write_text(r.ir.dump(1) + "\n", mb_ir);
      std::cerr << r.report["stats"].dump() << "\n";
      return write_text(r.report.dump(1) + "\n", out_path);
    }
    if (*link_cmd) {
      auto read = [](const std::string& file) {
        std::ifstream in(file);
        if (!in) throw optum::IrError(file + ": cannot open");
        try {
          return nlohmann::json::parse(in);
        } catch (const nlohmann::json::parse_error& e) {
          throw optum::IrError(file + ": invalid JSON: " + e.what());
        }
      };
      std::vector<optum::LinkSource> sources;
      for (const auto& f : link_sources) sources.push_back({f, read(f)});
      optum::LinkOptions lo;
      for (const auto& k : link_keys) lo.keys.push_back(optum::parse_link_key(k));
      if (link_country.find_first_not_of("0123456789") != std::string::npos)
        throw optum::IrError("--phone-country: digits only (44, 1, 353)");
      lo.phone_country = link_country;
      lo.redact = link_redact;
      if (const char* k = std::getenv("OPTUM_REDACT_KEY")) lo.redact_key = k;
      if (!link_truth.empty()) lo.truth = read(link_truth);
      const auto r = optum::link_records(sources, lo);
      if (link_format == "md") return write_text(optum::link_markdown(r), out_path);
      return write_text(r.dump(indent) + "\n", out_path);
    }
    if (*serve_cmd) {
      first_admin(serve_opt.users);
      serve_opt.log = [](const std::string& line) { std::cerr << line << std::endl; };
      return optum::serve(serve_opt);
    }
    if (*users_cmd) {
      if (*users_add) {
        const std::string pw = read_password("password for " + users_name + " (12 characters or more): ");
        optum::users_add(users_file, users_name, users_role, pw);
        std::cerr << users_name << " (" << users_role << ") -> " << users_file << "\n";
        return 0;
      }
      if (*users_rm) {
        if (!optum::users_remove(users_file, users_name)) throw optum::IrError("no user " + users_name);
        std::cerr << "removed " << users_name << "\n";
        return 0;
      }
      for (const auto& u : optum::users_list(users_file)) std::cout << u["user"].get<std::string>() << "\t" << u["role"].get<std::string>() << "\n";
      return 0;
    }
    if (*suite_cmd) {
      std::ifstream mi(suite_model);
      if (!mi) throw optum::IrError(suite_model + ": cannot open");
      optum::SuiteInputs si;
      si.model = nlohmann::ordered_json::parse(mi);
      si.recordings = suite_recordings;
      std::filesystem::create_directories(suite_out);
      for (const auto& [name, content] : optum::build_suite(si)) write_text(content, (std::filesystem::path(suite_out) / name).string());
      std::cerr << "builder's suite -> " << suite_out << "\n";
      return 0;
    }
    if (*disasm_cmd) {
      require_exists(disasm_path, "file");
      return write_json(optum::disassemble_binary(disasm_path), out_path, -1);
    }
    if (*tree_cmd) {
      require_exists(tree_path, "file");
      std::cout << optum::syntax_tree(tree_path);
      return 0;
    }
    if (*frontends_cmd) {
      const auto frontends = make_frontends(adapters, 0, adapter_timeout, "");
      std::optional<optum::Discovery> d;
      if (!list_path.empty()) {
        require_exists(list_path, "file or directory");
        d = optum::discover(list_path);
      }
      for (const auto& fe : frontends) {
        const auto& i = fe->info();
        std::cout << i.name << (i.version.empty() ? "" : " " + i.version) << "  ";
        for (std::size_t k = 0; k < i.file_patterns.size(); ++k) std::cout << (k ? "," : "") << i.file_patterns[k];
        if (d) {
          std::size_t n = 0;
          for (const auto& f : d->files) n += optum::matches_any(i.file_patterns, f) ? 1 : 0;
          std::cout << "  (" << n << " files)";
        }
        if (!i.command.empty()) std::cout << "  [" << i.command << "]";
        std::cout << "\n";
      }
      return 0;
    }
    if (*exp) return emit(load(export_path), export_view, out_path, indent);
    if (*check) {
      int failures = 0;
      for (const auto& f : check_files) {
        try {
          const optum::Graph g = load(f);
          std::cout << f << ": ok, " << g.nodes().size() << " nodes, " << g.edges().size()
                    << " edges\n";
        } catch (const optum::IrError& e) {
          std::cerr << e.what() << "\n";
          ++failures;
        }
      }
      return failures ? 1 : 0;
    }
    if (*merge) {
      optum::Graph merged;
      for (const auto& f : merge_files) merged.merge(load(f));
      optum::join_routes(merged);
      merged.source = merge_files.size() == 1 ? merge_files[0] : "merged";
      return write_json(optum::to_json(merged), out_path, indent);
    }
    if (*diag) {
      if (diag_graph.empty() == diag_path.empty()) {
        std::cerr << "optum: give a directory to analyse, or --graph with a saved graph (one of them)\n";
        return 2;
      }
      if (!diag_path.empty() && !std::filesystem::exists(diag_path)) {
        std::cerr << "optum: no such file or directory: " << diag_path << " (check the path)\n";
        return 2;
      }
      const optum::Graph g = diag_graph.empty() ? build_graph(diag_path, adapters, threads, adapter_timeout, quiet, compile_commands)
                                                : load(diag_graph);
      // The source, for analyses that read it (duplicated logic): the directory, or where a
      // saved graph says it came from.
      const std::string source_root = diag_graph.empty() ? diag_path : g.source;
      const optum::Diagnosis d = optum::diagnose(g, source_root);
      if (diag_format == "json") return write_json(optum::to_json(d), out_path, indent);
      return write_text(optum::to_markdown(d), out_path);
    }
    if (*verify_cmd) {
      std::ifstream in(verify_trace);
      if (!in) throw optum::IrError(verify_trace + ": cannot open");
      nlohmann::json trace;
      try {
        trace = nlohmann::json::parse(in);
      } catch (const nlohmann::json::parse_error& e) {
        throw optum::IrError(verify_trace + ": invalid JSON: " + e.what());
      }
      const auto report = optum::verify(load(verify_graph), trace);
      if (verify_json) std::cout << optum::dump_json(optum::to_json(report), indent) << "\n";
      else std::cout << optum::to_text(report);
      return report.recall() >= verify_min_recall ? 0 : 1;
    }
    if (*score) {
      const auto report = optum::score(load(expected_path), load(produced_path));
      if (score_json) std::cout << optum::dump_json(optum::to_json(report), indent) << "\n";
      else std::cout << optum::to_text(report);
      const bool pass = report.edges.precision() >= min_precision &&
                        report.edges.recall() >= min_recall;
      return pass ? 0 : 1;
    }
  } catch (const optum::IrError& e) {
    std::cerr << "optum: " << e.what() << "\n";
    return 1;
  } catch (const std::exception& e) {
    // Anything unforeseen (a file that can't be read as expected, a field of the wrong type in a
    // saved file): say so and exit 1 instead of aborting with a core dump.
    std::cerr << "optum: unexpected error: " << e.what() << "\n";
    return 1;
  }
  return 0;
}
