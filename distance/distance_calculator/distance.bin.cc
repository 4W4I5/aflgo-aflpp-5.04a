/**
 * This is a C++ port of ./distance.py
 *
 * Loris Reiff <loris.reiff@liblor.ch>
 */

#include <boost/program_options.hpp>
#include <boost/graph/adjacency_list.hpp>
#include <boost/graph/breadth_first_search.hpp>
#include <boost/graph/graphviz.hpp>
#include <boost/algorithm/string.hpp>
#include <boost/lexical_cast.hpp>

#include <iostream>
#include <string>
#include <unordered_map>
#include <cctype>   /* ISS-001 compat: isdigit for the ".<idx>" suffix check */

namespace po = boost::program_options;
namespace bo = boost;
using std::cout;
using std::cerr;
using std::exception;
using std::unordered_map;

struct Vertex {
    std::string name, label, shape;
};

struct Edge {
    std::string label;
};
typedef bo::property<bo::graph_name_t, std::string> graph_p;
typedef bo::adjacency_list<bo::vecS, bo::vecS, bo::directedS, Vertex, Edge, graph_p> graph_t;
typedef bo::graph_traits<graph_t>::vertex_descriptor vertex_desc;

static bool is_cg;

static inline std::string node_name(const std::string &name) {
    if (is_cg) {
        return "{" + name + "}";
    } else {
        return "{" + name + ":";
    }
}

/* Tolerant BB-name parsing (KNOWN-ISSUES #15/#19): name lists may carry
   surrounding whitespace and the trailing colon that aflgo-pass appends to
   BBnames.txt entries ("<file>:<line>:"). Normalise to the bare
   "<file>:<line>" form so graph matching, distance-map keys and output all
   agree, regardless of which spelling a producer or user supplied. */
static inline std::string norm_bb_name(const std::string &in) {
    std::string s = in;
    bo::trim(s);
    while (!s.empty() && s.back() == ':')
        s.pop_back();
    return s;
}

/* ISS-001 compatibility: aflgo-pass now names basic blocks
   "<file>:<line>.<idx>" (a per-function index keeps BBs of one source line
   unique), while target lists, hand-written files and legacy artifacts
   commonly use the bare "<file>:<line>" form. These helpers let the
   calculator accept either spelling interchangeably. */

static inline bool bb_core_matches(const std::string &core,
                                   const std::string &bare) {
    if (core == bare) return true;
    /* Accept the bare name plus a "." + all-digits index suffix. */
    if (core.size() > bare.size() + 1 &&
        core.compare(0, bare.size(), bare) == 0 && core[bare.size()] == '.') {
        for (size_t i = bare.size() + 1; i < core.size(); ++i)
            if (!isdigit(static_cast<unsigned char>(core[i]))) return false;
        return true;
    }
    return false;
}

/* Node labels are brace-wrapped ("{...}", optionally with a trailing
   colon); compare the label's core against the requested name, tolerating
   the optional ".<idx>" index suffix. */
static inline bool bb_label_matches(const std::string &label,
                                    const std::string &bare) {
    std::string core = label;
    if (!core.empty() && core.front() == '{') core.erase(core.begin());
    while (!core.empty() && (core.back() == '}' || core.back() == ':'))
        core.pop_back();
    return bb_core_matches(core, bare);
}

/* Look up a BB name in the distance map under either key spelling: the
   exact (possibly indexed) form first, then the bare "<file>:<line>" base
   form. Returns m.end() when neither is present. */
static inline unordered_map<std::string, double>::iterator
find_bb_distance(unordered_map<std::string, double> &m,
                 const std::string &name) {
    auto it = m.find(name);
    if (it != m.end()) return it;
    auto dot = name.find_last_of('.');
    if (dot != std::string::npos && dot > 0) {
        bool digits = true;
        for (size_t i = dot + 1; i < name.size(); ++i)
            if (!isdigit(static_cast<unsigned char>(name[i]))) {
                digits = false;
                break;
            }
        if (digits) {
            it = m.find(name.substr(0, dot));
            if (it != m.end()) return it;
        }
    }
    return m.end();
}

std::vector<vertex_desc> find_nodes(const graph_t &G, const std::string &name){
    std::string bare = norm_bb_name(name);
    if (bare.empty()) return {};
    std::string n_name = node_name(bare);
    // memoization
    static unordered_map<std::string, std::vector<vertex_desc>> mem;
    auto ver_itr = mem.find(n_name);
    if (ver_itr != mem.end()) return ver_itr->second;

    std::vector<vertex_desc> ret;
    bo::graph_traits<graph_t>::vertex_iterator vi, vi_end;
    for (boost::tie(vi, vi_end) = vertices(G); vi != vi_end; ++vi) {
        /* ISS-001 compat: match the bare name and its indexed
           "<name>.<idx>" label variants alike. */
        if (bb_label_matches(G[*vi].label, bare)) {
            ret.push_back(*vi);
        }
    }
    mem[n_name] = ret;
    return ret;
}

// for testing
vertex_desc _get_ver(const graph_t &G, const std::string &name){
    bo::graph_traits<graph_t>::vertex_iterator vi, vi_end;
    for (boost::tie(vi, vi_end) = vertices(G); vi != vi_end; ++vi) {
        if(G[*vi].name.find(name) != std::string::npos) {
            return *vi;
        }
    }
    return -1;
}

inline void init_distances_from(const graph_t &G, vertex_desc from, std::vector<int> &dists) {
    auto dist_pmap = bo::make_iterator_property_map(dists.begin(), get(bo::vertex_index, G));
    auto vis = bo::make_bfs_visitor(bo::record_distances(dist_pmap, bo::on_tree_edge()));
    bo::breadth_first_search(G, from, bo::visitor(vis));
}

void distance(
    const graph_t &G,
    const std::string &raw_name,
    const std::vector<vertex_desc> &targets,
    std::ofstream &out,
    unordered_map<std::string, double> &bb_distance
) {
    /* KNOWN-ISSUES #19: accept names with whitespace / trailing colons and
       emit the normalised bare "<file>:<line>" key. */
    const std::string name = norm_bb_name(raw_name);
    if (name.empty()) return;

    /* ISS-001 compat: the distance map may be keyed by the indexed form
       (callsite lists written by aflgo-pass) or by the bare "<file>:<line>"
       form (target lists); find_bb_distance() tries both spellings. */
    if (not is_cg) {
        auto d_it = find_bb_distance(bb_distance, name);
        if (d_it != bb_distance.end()) {
            out << name << ","
                << bo::lexical_cast<std::string>(10 * d_it->second) << "\n";
            return;
        }
    }

    double distance = -1;
    for (vertex_desc n : find_nodes(G, name)) {
        std::vector<int> distances(bo::num_vertices(G), 0);
        init_distances_from(G, n, distances);

        double d = 0.0;
        unsigned i = 0;
        if (is_cg) {
            for (vertex_desc t : targets) {
                auto shortest = distances[t];           // shortest distance from n to t
                if (shortest == 0 and n != t) continue; // not reachable
                d += 1.0 / (1.0 + static_cast<double>(shortest));
                ++i;
            }
        } else {
            for (auto &bb_d_entry : bb_distance) {
                double di = 0.0;
                unsigned ii = 0;
                for (auto t : find_nodes(G, bb_d_entry.first)) {
                    auto shortest = distances[t];           // shortest distance from n to t
                    if (shortest == 0 and n != t) continue; // not reachable
                    di += 1.0 / (1.0 + 10 * bb_d_entry.second + static_cast<double>(shortest));
                    ++ii;
                }
                if (ii != 0) {
                    d += di / static_cast<double>(ii);
                    ++i;
                }
            }
        }
        double tmp = static_cast<double>(i) / d;
        if (d != 0 and (distance == -1 or distance > tmp)) {
            distance = tmp;
        }
    }

    if (distance != -1) {
        out << name << "," << bo::lexical_cast<std::string>(distance) << "\n";
    }
}

std::vector<vertex_desc> cg_calculation(
    graph_t &G,
    std::ifstream &target_stream
) {
    cout << "Loading targets..\n";
    std::vector<vertex_desc> targets;
    for (std::string line; getline(target_stream, line); ) {
        bo::trim(line);
        for (auto t : find_nodes(G, line)) {
            targets.push_back(t);
        }
    }
    if (targets.empty()) {
        /* KNOWN-ISSUES #18: say why nothing was computed instead of a
           silent empty result. */
        cerr << "[!] WARNING: none of the target lines matched a node in "
                "this graph; distances cannot be computed (the -t file must "
                "list names that appear as nodes, e.g. function names for "
                "the call graph)\n";
        /* ISS-015: an unusable result must not exit 0 - callers that only
           check the return code would see success with no output file. */
        exit(1);
    }
    return targets;
}

std::vector<vertex_desc> cfg_calculation(
    graph_t &G,
    std::ifstream &targets_stream,
    std::ifstream &cg_distance_stream,
    std::ifstream &cg_callsites_stream,
    unordered_map<std::string, double> &cg_distance,
    unordered_map<std::string, double> &bb_distance
) {
    std::vector<vertex_desc> targets;
    for (std::string line; getline(cg_distance_stream, line); ) {
        bo::trim(line);
        if (line.empty()) continue;
        std::vector<std::string> splits;
        bo::algorithm::split(splits, line, bo::is_any_of(","));
        if (splits.size() != 2) {
            cerr << "Warning: skipping malformed call-graph distance line \""
                 << line << "\" (expected <name>,<distance>)\n";
            continue;
        }
        try {
            cg_distance[splits[0]] = std::stod(splits[1]);
        } catch (const std::exception &e) {
            cerr << "Warning: non-numeric distance in call-graph distance "
                    "line \"" << line << "\": " << e.what() << "\n";
        }
    }
    if (cg_distance.empty()) {
        cerr << "Call graph distance file is empty.\n";
        /* ISS-015: see cg_calculation() - unusable result, non-zero RC. */
        exit(1);
    }

    for (std::string line; getline(cg_callsites_stream, line); ) {
        bo::trim(line);
        if (line.empty()) continue;
        std::vector<std::string> splits;
        bo::algorithm::split(splits, line, bo::is_any_of(","));
        if (splits.size() != 2) {
            cerr << "Warning: skipping malformed call-sites line \""
                 << line << "\" (expected <bb>,<function>)\n";
            continue;
        }
        std::string bb = norm_bb_name(splits[0]);
        std::string fn = norm_bb_name(splits[1]);
        if (not bb.empty() && not find_nodes(G, bb).empty()) {
            if (cg_distance.find(fn) != cg_distance.end()) {
                if (bb_distance.find(bb) != bb_distance.end()) {
                    if (bb_distance[bb] > cg_distance[fn]) {
                        bb_distance[bb] = cg_distance[fn];
                    }
                } else {
                    bb_distance[bb] = cg_distance[fn];
                }
            }
        }
    }
    cout << "Adding target BBs (if any)..\n";
    unsigned n_tlines = 0, n_tmatched = 0;
    for (std::string line; getline(targets_stream, line); ) {
        bo::trim(line);
        if (line.empty()) continue;
        ++n_tlines;
        size_t found = line.find_last_of('/');
        if (found != std::string::npos)
            line = line.substr(found+1);
        std::string bb = norm_bb_name(line);
        if (bb.empty()) continue;
        if (not find_nodes(G, bb).empty()) {
            bb_distance[bb] = 0.0;
            ++n_tmatched;
            cout << "Added target BB " << bb << "!\n";
        }
    }
    /* KNOWN-ISSUES #18: report partial/total target misses instead of
       passing silently with an empty result. */
    if (n_tlines == 0) {
        cerr << "[!] WARNING: the targets file is empty; no target BB was "
                "seeded for this graph\n";
    } else if (n_tmatched == 0) {
        cerr << "[!] WARNING: none of the " << n_tlines << " target line(s) "
                "matched a node in this control-flow graph (check "
                "<file>:<line> formatting against the CFG labels)\n";
    } else if (n_tmatched < n_tlines) {
        cerr << "[!] WARNING: only " << n_tmatched << " of " << n_tlines
             << " target line(s) matched a node in this control-flow graph\n";
    }
    return targets;
}

std::ifstream open_file(const std::string &filename) {
    std::ifstream filestream(filename);
    if (not filestream) {
        cerr << "Error: " << strerror(errno) << ": " << filename << "\n";
        exit(1);
    }
    return filestream;
}

int main(int argc, char *argv[]) {
    po::variables_map vm;
    try {
        po::options_description desc("AFLGo distance calculator Port");
        desc.add_options()
                ("help,h", "produce help message")
                ("dot,d", po::value<std::string>()->required(), "Path to dot-file representing the "
                                                           "graph.")
                ("targets,t", po::value<std::string>()->required(), "Path to file specifying Target"
                                                                    " nodes.")
                ("out,o", po::value<std::string>()->required(), "Path to output file containing "
                                                                "distance for each node.")
                ("names,n", po::value<std::string>()->required(), "Path to file containing name for"
                                                                  " each node.")
                ("cg_distance,c", po::value<std::string>(), "Path to file containing call graph "
                                                            "distance.")
                ("cg_callsites,s", po::value<std::string>(), "Path to file containing mapping "
                                                             "between basic blocks and called "
                                                             "functions.")
                ;

        po::store(po::parse_command_line(argc, argv, desc), vm);
        if (vm.count("help")) {
            cout << desc << "\n";
            return 0;
        }
        po::notify(vm);
    }
    catch(exception& e) {
        cerr << "error: " << e.what() << "\n";
        return 1;
    }
    catch(...) {
        cerr << "Exception of unknown type!\n";
        /* ISS-015: do not fall through with an unpopulated options map -
           the subsequent vm[...] lookups would throw again. */
        return 1;
    }

    std::ifstream dot = open_file(vm["dot"].as<std::string>());
    cout << "Parsing " << vm["dot"].as<std::string>() << " ..\n";
    graph_t graph(0);
    bo::dynamic_properties dp(bo::ignore_other_properties);
    dp.property("node_id", get(&Vertex::name,  graph));
    dp.property("label",   get(&Vertex::label, graph));
    dp.property("shape",   get(&Vertex::shape, graph));
    dp.property("label",   get(&Edge::label,   graph));
    boost::ref_property_map<graph_t *, std::string> gname(get_property(graph, bo::graph_name));
    dp.property("label",    gname);

    if (!read_graphviz(dot, graph, dp)) {
        cerr << "Error while parsing " << vm["dot"].as<std::string>() << std::endl;
        return 1;
    }
    is_cg = get_property(graph, bo::graph_name).find("Call graph") != std::string::npos;
    cout << "Working on " << (is_cg ? "callgraph" : "control flow graph") << "\n";

    std::ifstream targets_stream = open_file(vm["targets"].as<std::string>());
    std::ifstream names = open_file(vm["names"].as<std::string>());
    std::vector<vertex_desc> targets;
    unordered_map<std::string, double> cg_distance;
    unordered_map<std::string, double> bb_distance;

    if (is_cg) {
        targets = cg_calculation(graph, targets_stream);
    } else {
        if (not vm.count("cg_distance")) {
            cerr << "error: the required argument for option '--cg_distance' is missing\n";
            exit(1);
        }
        if (not vm.count("cg_callsites")) {
            cerr << "error: the required argument for option '--cg_callsites' is missing\n";
            exit(1);
        }
        std::ifstream cg_distance_stream = open_file(vm["cg_distance"].as<std::string>());
        std::ifstream cg_callsites_stream = open_file(vm["cg_callsites"].as<std::string>());

        /* ISS-003: guard the caller extraction against dot-less / short -d
           paths. A path with fewer than two '.'-separated tokens (e.g. a
           bare "cfg" file) made splits.end()[-2] read out of bounds; fall
           back to the full basename in that case. */
        std::vector<std::string> splits;
        bo::algorithm::split(splits, vm["dot"].as<std::string>(), bo::is_any_of("."));
        std::string caller;
        if (splits.size() >= 2) {
            caller = splits[splits.size() - 2];
        } else {
            const std::string &dotpath = vm["dot"].as<std::string>();
            std::size_t slash = dotpath.find_last_of('/');
            caller = (slash == std::string::npos) ? dotpath : dotpath.substr(slash + 1);
        }
        cout << "Loading cg_distance for function '" << caller << "'..\n";
        targets = cfg_calculation(graph, targets_stream, cg_distance_stream,
                                  cg_callsites_stream, cg_distance, bb_distance);
    }

    cout << "Calculating distance..\n";
    std::ofstream outstream(vm["out"].as<std::string>());
    for (std::string line; getline(names, line); ) {
        bo::trim(line);
        distance(graph, line, targets, outstream, bb_distance);
    }

    return 0;
}
