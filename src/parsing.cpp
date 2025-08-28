/*!
 *  @file parsing.cpp
 *  @brief Implementation of the configuration parsing functionality.
 *
 *  This file contains the implementation of functions to parse a configuration
 *  file for a resource management system.
 */


#include "helper.hpp"
#include "parsing.hpp"

/**
 * @brief Parse a single item from a string in the format "name:qty".
 *
 * @param token The string to parse.
 * @return An Item struct containing the name and quantity.
 * @throws std::runtime_error if the format is incorrect.
 */
static Item parse_item(std::string token) {
	if (std::count(token.begin(), token.end(), ':') > 1) {
		throw std::runtime_error("Bad number of ':' expected only one.");
	}
    auto colon = token.find(':');
    if (colon == std::string::npos)
        throw std::runtime_error("Bad item (no colon): '" + std::string(token) + "'");

    std::string name_sv = trim(token.substr(0, colon));
    if (name_sv.empty())
        throw std::runtime_error("Bad item (empty name): '" + std::string(token) + "'");

    std::string qty_sv = trim(token.substr(colon + 1));
    int qty = std::stoi(qty_sv.data());
    if (qty < 0)
        throw std::runtime_error("Bad item (qty): '" + std::string(token) + "'");

    return {std::string(name_sv), qty};
}

/**
 * @brief Parse a list of items from a string, where items are separated by semicolons.
 *
 * @param list The string containing the list of items.
 * @return A vector of Item structs parsed from the string.
 */
static std::vector<Item> parse_item_list(std::string list) {
    std::vector<Item> items;
    size_t start = 0;
    while (start < list.size()) {
        size_t end = list.find(';', start);
        std::string tok = (end == std::string::npos) ? list.substr(start) : list.substr(start, end - start);
        tok = trim(tok);
        if (!tok.empty()) items.push_back(parse_item(tok));
        if (end == std::string::npos) break;
        start = end + 1;
    }
    return items;
}

///< @brief Namespace for regex patterns used in parsing.
namespace detail {
	const std::regex re_trim_comments(R"(#[^\n]*)");
    const std::regex re_stock(R"(^([^:<]+):(\d+)$)");
    const std::regex re_process(R"(^\s*([^:#]+?)\s*:\s*\(([^)]*)\)\s*:\s*(?:\(([^)]*)\))?\s*:\s*(\d+))");
    const std::regex re_optimize(R"(^\s*optimize\s*:\s*\(([^)]*)\)\s*)", std::regex::icase);
}


/**
 * @brief Build a distance map for the given goal item, recursively updating the distances of its needs.
 *
 * @param goal The name of the goal item.
 * @param depth The current depth in the recursion, used to calculate distances.
 * @param cfg The configuration containing processes and their needs/results.
 */
void build_dist_map(const std::string& goal, const double depth, Config& cfg) {
    for (const Process& proc : cfg.processes) {
        for (const Item& item : proc.results) {
            if (item.name == goal) {
                bool deadend = true;
                for (const Item& need : proc.needs) {
                    if (cfg.dist.find(need.name) == cfg.dist.end()) {
                        cfg.dist[need.name] = depth + 1.0;
                        deadend = false;
                    }
                    if (!deadend) {
                        build_dist_map(need.name, depth + 1, cfg);
                    }
                }
            }
        }
    }
}


/**
 * @brief Give a signature for a multiset of items.
 *
 * This function generates a deterministic signature for a vector of items by sorting them by name
 * and concatenating their names and quantities into a string.
 *
 * @param items The vector of items to generate a signature for.
 *
 * @return A string representing the signature of the items.
 */
static std::string signature_of(const std::vector<Item>& items) {
    if (items.empty()) return {}; // empty signature

    // Sort by name so we can build a deterministic signature.
    std::vector<std::pair<std::string, int>> pairs;
    pairs.reserve(items.size());
    for (auto& item : items) pairs.emplace_back(item.name, item.qty);
    std::sort(pairs.begin(), pairs.end(),
              [](const auto& a, const auto& b){ return a.first < b.first; });

    // Build a key with length-prefixing. format: name=qty;...
    std::string key;
    key.reserve(pairs.size() * 16);
    for (const auto& [name, qty] : pairs) {
        key += name;
        key.push_back('=');
        key += std::to_string(qty);
        key.push_back(';');
    }
    return key;
}

/**
 * @brief Detect obvious cycles in the processes by checking if a process can lead back to itself.
 *
 * This function iterates through the processes and checks if any process can lead back to itself
 * through its results and needs, marking them as being in a cycle.
 * We consider a cycle obvious if each process produce exactly the items needed by the next process until the first one is reached again.
 *
 *
 * @param cfg The configuration containing the processes to check for cycles.
 */
void detect_obvious_cycles(Config& cfg) {
    const int proc_count = static_cast<int>(cfg.processes.size());
    if (proc_count == 0)
        return;

    // Reset
    for (auto& p : cfg.processes)
        p.in_cycle = false;

    // Precompute strict signatures
    std::vector<std::string> need_sig(proc_count);
    std::vector<std::string> result_sig(proc_count);
    need_sig.reserve(proc_count);
    result_sig.reserve(proc_count);

    for (int i = 0; i < proc_count; ++i) {
        need_sig[i]   = signature_of(cfg.processes[i].needs);
        result_sig[i] = signature_of(cfg.processes[i].results);
    }

    // Map: signature with processes that require exactly that multiset
    std::unordered_map<std::string, std::vector<int>> by_need_sig;
    by_need_sig.reserve(proc_count * 2);
    for (int i = 0; i < proc_count; ++i) {
        by_need_sig[need_sig[i]].push_back(i);
    }

    // Build adjacency: i adjacent with j if results(i) == needs(j)
    std::vector<std::vector<int>> adj(proc_count);
    std::vector<bool> self_edge(proc_count, false);
    for (int i = 0; i < proc_count; ++i) {
        if (cfg.processes[i].results.empty()) continue;

        auto it = by_need_sig.find(result_sig[i]); // get vector of processes that need exactly the same multiset of items
        if (it == by_need_sig.end()) continue;

        auto& dests = adj[i];
        dests = it->second;
        // in case multiple identical indices got inserted
        std::sort(dests.begin(), dests.end());
        dests.erase(std::unique(dests.begin(), dests.end()), dests.end());

        if (!dests.empty() && std::binary_search(dests.begin(), dests.end(), i)) {
            self_edge[i] = true; // self-loop
        }
    }

    // Tarjan’s SCC (Strongly Connected Components) to find cycles
    std::vector<int> index(proc_count, -1);
    std::vector<int> low(proc_count, 0);
    std::vector<int> stack;
    std::vector<bool> on_stack(proc_count, false);
    stack.reserve(proc_count);
    int idx = 0;

    std::function<void(int)> dfs = [&](const int pid) {
        idx++;
        index[pid] = idx;
        low[pid] = idx;
        stack.push_back(pid);
        on_stack[pid] = true;

        for (int next_pid : adj[pid]) {
            if (index[next_pid] == -1) {
                dfs(next_pid);
                low[pid] = std::min(low[pid], low[next_pid]);
            } else if (on_stack[next_pid]) {
                low[pid] = std::min(low[pid], index[next_pid]);
            }
        }

        // Root of an SCC
        if (low[pid] == index[pid]) {
            std::vector<int> cycle;
            int tmp_pid;
            do {
                tmp_pid = stack.back();
                stack.pop_back();
                on_stack[tmp_pid] = false;
                cycle.push_back(tmp_pid);
            } while (tmp_pid != pid);

            if (cycle.size() > 1) {
                for (int pid_cycle : cycle)
                    cfg.processes[pid_cycle].in_cycle = true;
            } else {
                // Single node: only mark if strict self-loop exists
                int pid_cycle = cycle[0];
                if (self_edge[pid_cycle])
                    cfg.processes[pid_cycle].in_cycle = true; // auto cycle
            }
        }
    };

    for (int pid = 0; pid < proc_count; ++pid) {
        if (index[pid] == -1) dfs(pid);
    }

    // Put in_cycle to false if it is the only process producing the item
    for (Process &proc : cfg.processes) {
        if (proc.in_cycle) {
            for (Item &item : proc.results) {
                bool only_producer = true;
                for (Process &other_proc : cfg.processes) {
                    if (other_proc.name != proc.name &&
                        std::find(other_proc.results.begin(), other_proc.results.end(), item) != other_proc.results.end()) {
                        only_producer = false;
                        break;
                    }
                }
                if (only_producer) {
                    proc.in_cycle = false;
                    break; // No need to check other items
                }
            }
        }
    }

}



/**
 * @brief Recursively select processes that produce the target item and their dependencies.
 *
 * This function traverses the processes in the configuration and selects those that produce
 * the target item, recursively including all processes that are needed by them.
 *
 * @param cfg The configuration containing the processes.
 * @param selected_processes A set to keep track of selected process names.
 * @param target The target item to search for in the results of the processes.
 */
void select_processes_rec(Config &cfg, std::unordered_set<std::string>& selected_processes, const Item& target) {
    for (const Process &proc : cfg.processes) {
        if (std::find(proc.results.begin(), proc.results.end(), target) != proc.results.end()) {
            if (selected_processes.find(proc.name) == selected_processes.end()) {
                selected_processes.insert(proc.name);
                for (const Item &need : proc.needs) {
                    select_processes_rec(cfg, selected_processes, need);
                }
            }
        }
    }
}


/**
 * @brief Select processes based on the optimization keys in the configuration.
 *
 * This function iterates through the optimization keys and selects processes that are needed
 * to produce the items specified in those keys, excluding the "time" key.
 *
 * @param cfg The configuration containing the processes and optimization keys.
 */
void processes_selection(Config &cfg) {
    std::unordered_set<std::string> selected_processes;
    for (const auto &goal : cfg.optimizeKeys) {
        if (goal != "time") {
            Item target{goal, 0};
            select_processes_rec(cfg, selected_processes, target);
        }
    }

    // Remove processes not in the selection
    std::vector<Process> filtered_processes;
    for (const Process &proc : cfg.processes) {
        if (selected_processes.find(proc.name) != selected_processes.end()) {
            filtered_processes.push_back(proc);
        }
    }
    if (!filtered_processes.empty()) {
        cfg.processes = std::move(filtered_processes);
    }
}


/**
 * @brief Recursively calculate the maximum stocks needed for each item.
 *
 * This function updates the needed and produced stocks for the target item and its dependencies.
 *
 * @param cfg The configuration containing processes and their needs/results.
 * @param explored_processes A set to keep track of already explored processes to avoid cycles.
 * @param needed_stocks A map to keep track of the total needed stocks for each item.
 * @param produced_stocks A map to keep track of the total produced stocks for each item.
 * @param target The target item to calculate stocks for.
 */
void max_stocks_rec(Config &cfg, std::unordered_set<std::string>& explored_processes,
                    std::unordered_map<std::string, int> &needed_stocks,
                    std::unordered_map<std::string, int> &produced_stocks, const Item &target) {
    for (const Process &proc : cfg.processes) {
        if (std::find(proc.results.begin(), proc.results.end(), target) != proc.results.end()) {
            if (explored_processes.find(proc.name) == explored_processes.end()) {
                explored_processes.insert(proc.name);
                for (const Item &need : proc.needs) {
                    if (needed_stocks.find(need.name) == needed_stocks.end()) {
                        needed_stocks[need.name] = 0;
                    }
                    needed_stocks[need.name] += need.qty;
                    // Recursively calculate stocks for the needed items
                    max_stocks_rec(cfg, explored_processes, needed_stocks, produced_stocks, need);
                }
                for (const Item &result : proc.results) {
                    if (produced_stocks.find(result.name) == produced_stocks.end()) {
                        produced_stocks[result.name] = 0;
                    }
                    produced_stocks[result.name] += result.qty;
                }
            }
        }
    }
}


/**
 * @brief Build the maximum stocks for each item based on the optimization keys.
 *
 * This function calculates the maximum stocks for each item based on the processes and their dependencies,
 * and sets the limiting item and its initial stock in the configuration.
 *
 * @param cfg The configuration containing processes, initial stocks, and optimization keys.
 */
void build_max_stocks(Config &cfg) {
    std::unordered_map<std::string, int> needed_stocks;
    std::unordered_map<std::string, int> produced_stocks;
    std::unordered_set<std::string> explored_processes;
    std::string not_time_goal;
    for (const auto &goal : cfg.optimizeKeys) {
        if (goal != "time") {
            Item target{goal, 0};
            not_time_goal = goal;
            max_stocks_rec(cfg, explored_processes, needed_stocks, produced_stocks, target);
        }
    }

    // Final stock is the difference between produced and needed stocks
    std::unordered_map<std::string, int> final_stocks;
    for (const auto& pair: needed_stocks) {
        int needed_stock = pair.second;
        int produced_stock = 0;
        if (produced_stocks.find(pair.first) != produced_stocks.end())
            produced_stock = produced_stocks[pair.first];
        final_stocks[pair.first] = produced_stock - needed_stock;
    }
    // Add stocks that are only produced
    for (const auto& pair : produced_stocks) {
        if (final_stocks.find(pair.first) == final_stocks.end()) {
            final_stocks[pair.first] = pair.second;
        }
    }

    // find min stock in final_stocks
    int min_stock = std::numeric_limits<int>::max();
    std::string min_stock_name;
    for (const auto& pair : final_stocks) {
        if (pair.second >= 0 && pair.second < min_stock && pair.first != not_time_goal) {
            if (pair.second == 0 && cfg.initialStocks.find(pair.first) == cfg.initialStocks.end()) {
                // If the stock is 0 but not in initial stocks, we cannot use it as a limiting item
                continue;
            }
            min_stock_name = pair.first;
            min_stock = pair.second;
        }
    }

    cfg.maxStocks.limiting_item = min_stock_name;
    std::unordered_map<std::string, int> max_stocks{}; // Maximum stock for each item, keyed by item name.
    std::unordered_map<std::string, double> max_stocks_factors{}; // Factors to calculate max stock from current limiting item stock at each process choice, keyed by item name. If -1.0, means no limit on the item.

    // If min_stock (limiting item) is 0, means as much is produced as needed, so we can only use the initial stock
    if (min_stock == 0) {
        int init_limiting_stock = cfg.initialStocks[min_stock_name];
        cfg.maxStocks.limiting_initial_stock = init_limiting_stock;
        for (const auto& pair : final_stocks) {
            if (pair.first == min_stock_name) {
                max_stocks[pair.first] = init_limiting_stock;
            } else {
                double factor = std::max(static_cast<double>(needed_stocks[min_stock_name]), static_cast<double>(init_limiting_stock));
                max_stocks[pair.first] = static_cast<int>(static_cast<double>(needed_stocks[pair.first]) * factor);
            }
        }
    } else {
        // If min_stock is greater than 0, we keep a factor to calculate max_stock from the limiting current stock at each process choice
        cfg.maxStocks.limiting_initial_stock = -1; // -1 means we have to use factor to calculate max stock from current limiting item stock at each process choice
        for (const auto& pair : final_stocks) {
            max_stocks_factors[pair.first] = static_cast<double>(needed_stocks[pair.first]) / static_cast<double>(min_stock);
            if (pair.first == min_stock_name) {
                max_stocks_factors[pair.first] = -1.0; // No limit on the limiting item
            }
        }
    }

    // No limit on optimized items
    for (const auto& goal : cfg.optimizeKeys) {
        if (goal != "time") {
            max_stocks[goal] = std::numeric_limits<int>::max();
            max_stocks_factors[goal] = -1.0; // No factor needed for optimized items
        }
    }


    // Fill the maxStocks structure in the configuration
    const int item_count = static_cast<int>(cfg.item_to_id.size());
    cfg.maxStocks.abs_cap_by_id.assign(item_count, -1);
    cfg.maxStocks.factor_by_id.assign(item_count, -1.0);
    for (auto& [name, cap] : max_stocks)
        cfg.maxStocks.abs_cap_by_id[cfg.item_to_id[name]] = cap;
    for (auto& [name, fac] : max_stocks_factors)
        cfg.maxStocks.factor_by_id[cfg.item_to_id[name]] = fac;

}


/**
 * @brief Get or create an ID for a given string (item name), updating the mapping and vector accordingly.
 *
 * This function checks if the string already has an ID in the map. If it does, it returns that ID.
 * If not, it creates a new ID, adds it to the map and vector, and returns the new ID.
 *
 * @param s The string to get or create an ID for.
 * @param map The mapping from string to ID.
 * @param vec The vector of strings to maintain order.
 * @return The ID associated with the string.
 */
static int get_or_make_id(const std::string& s,
                          std::unordered_map<std::string,int>& map,
                          std::vector<std::string>& vec) {
    auto it = map.find(s);
    if (it != map.end()) return it->second;
    int id = static_cast<int>(vec.size());
    map.emplace(s, id);
    vec.push_back(s);
    return id;
}


/**
 * @brief Build the item index and IDs for the configuration.
 *
 * This function populates the item_to_id and id_to_item mappings in the configuration,
 * ensuring that all items from initial stocks and processes are indexed correctly.
 * It also fills the needs_by_id and results_by_id vectors in each process.
 *
 * @param cfg The configuration to build the item index for.
 */
void build_item_index_and_ids(Config& cfg) {
    cfg.item_to_id.clear();
    cfg.id_to_item.clear();

    // Collect all item names from stocks and processes
    for (auto& [name, _] : cfg.initialStocks)
        get_or_make_id(name, cfg.item_to_id, cfg.id_to_item);
    for (auto& p : cfg.processes) {
        for (auto& it : p.needs)
            get_or_make_id(it.name, cfg.item_to_id, cfg.id_to_item);
        for (auto& it : p.results)
            get_or_make_id(it.name, cfg.item_to_id, cfg.id_to_item);
    }

    // Fill ID-based vectors on processes
    for (auto& p : cfg.processes) {
        p.needs_by_id.clear();
        p.needs_by_id.reserve(p.needs.size());
        p.results_by_id.clear();
        p.results_by_id.reserve(p.results.size());
        for (auto& it : p.needs)
            p.needs_by_id.emplace_back(cfg.item_to_id[it.name], it.qty);
        for (auto& it : p.results)
            p.results_by_id.emplace_back(cfg.item_to_id[it.name], it.qty);
    }

}


Config parse_config(std::istream &in) {
    Config cfg;
    std::string line;
    size_t lineno = 0;

    enum class Section { STOCKS, PROCESSES, OPTIMIZE } section = Section::STOCKS;

    bool optimize_line_found = false; // Only one optimize line is allowed

    while (std::getline(in, line)) {
        ++lineno;
        std::string trimmed(line);
        trimmed = std::string(trim(trimmed));
        if (trimmed.empty() || trimmed.front() == '#') continue;

		trimmed = std::regex_replace(trimmed, detail::re_trim_comments, "");
        std::smatch m;
        switch (section) {
            case Section::STOCKS:
                if (std::regex_match(trimmed, m, detail::re_stock)) {
					int value = std::stoi(m[2].str());
                    if (cfg.initialStocks.find(m[1].str()) != cfg.initialStocks.end()) {
                        cfg.initialStocks[m[1].str()] += value;
                    }
                    else {
                        cfg.initialStocks.emplace(m[1].str(), value);
                    }
					if (cfg.initialStocks[m[1].str()] < 0)
						throw std::runtime_error("Invalid initial stock value for " + std::string(m[1].str()));
                    break;
                }
                if (std::regex_match(trimmed, m, detail::re_process)) {
                    section = Section::PROCESSES; // fall‑through to parse as process
                } else {
                    throw std::runtime_error("Expected stock or process at line " + std::to_string(lineno));
                }
            case Section::PROCESSES:
                if (std::regex_match(trimmed, m, detail::re_process)) {
                    Process p;
                    p.name = trim(m[1].str());
                    p.needs = parse_item_list(m[2].str());
                    p.results = parse_item_list(m[3].str());
                    p.delay = std::stoi(m[4].str());
                    cfg.processes.emplace_back(std::move(p));
                    break;
                }
                if (std::regex_match(trimmed, m, detail::re_optimize)) {
                    section = Section::OPTIMIZE;
                } else {
                    throw std::runtime_error("Expected process or optimize at line " + std::to_string(lineno));
                }
            case Section::OPTIMIZE:
                if (std::regex_match(trimmed, m, detail::re_optimize) && !optimize_line_found) {
                    optimize_line_found = true;
                    std::string inside = m[1];
                    size_t start = 0;
                    while (start < inside.size()) {
                        size_t end = inside.find(';', start);
                        std::string tok{trim(inside.substr(start, end - start))};
                        if (!tok.empty()) cfg.optimizeKeys.push_back(tok);
                        if (end == std::string::npos) break;
                        start = end + 1;
                    }
                } else if (optimize_line_found) {
                    throw std::runtime_error("Multiple optimize lines found at line " + std::to_string(lineno));
                } else {
                    throw std::runtime_error("Unexpected content after optimize at line " + std::to_string(lineno));
                }
                break;
        }
    }

    if (cfg.optimizeKeys.empty()) {
        throw std::runtime_error("Missing optimize section");
	}

	for (std::string& key : cfg.optimizeKeys) {
		if (cfg.initialStocks.find(key) != cfg.initialStocks.end() || key == "time")
			continue;
		bool found = false;
		for (auto& p : cfg.processes) {
			Item item = {key, 0};
			if (std::find(p.needs.begin(), p.needs.end(), item) != p.needs.end() || std::find(p.results.begin(), p.results.end(), item) != p.results.end()) {
				found = true;
				break;
			}
		}
		if (!found) {
			throw std::runtime_error("Invalid stock to optimize");
		}
	}

	if (cfg.initialStocks.find("time") != cfg.initialStocks.end()) {
		throw std::runtime_error("Time cannot be in initial stock");
	}

	for (auto& p : cfg.processes) {
		Item item = {"time", 0};
		if (std::find(p.needs.begin(), p.needs.end(), item) != p.needs.end() || std::find(p.results.begin(), p.results.end(), item) != p.results.end()) {
			throw std::runtime_error("Time cannot be in process need or result");
		}
	}

    // check if several processes have the same name
    std::unordered_set<std::string> process_names;
    for (const Process &proc : cfg.processes) {
        if (process_names.find(proc.name) != process_names.end()) {
            throw std::runtime_error("Duplicate process name: '" + proc.name + "'");
        }
        process_names.insert(proc.name);
    }

    return cfg;
}


Config parse_config_for_simulation(std::istream &in) {
    Config cfg = parse_config(in);

    // Initialize the distance map for optimization keys
    for (const std::string& goal : cfg.optimizeKeys) {
        if (goal != "time") {
            cfg.dist[goal] = 0.0;
            build_dist_map(goal, 0.0, cfg);
            break;
        }
    }

    // Remove processes that are not needed for production of the optimization keys
    if (cfg.optimizeKeys.size() != 1 || cfg.optimizeKeys[0] != "time") {
        processes_selection(cfg);
    }

    build_item_index_and_ids(cfg);

    // Build the max_stock map representing the maximum stock for each item
    if (cfg.optimizeKeys.size() != 1 || cfg.optimizeKeys[0] != "time") {
        build_max_stocks(cfg);
    }

    // Detect obvious cycles in the processes
    detect_obvious_cycles(cfg);

    // Prepare the needers_by_item vector
    int item_count = static_cast<int>(cfg.item_to_id.size());
    cfg.needers_by_item.assign(item_count, {});
    for (size_t pid = 0; pid < cfg.processes.size(); ++pid) {
        for (auto [id, q] : cfg.processes[pid].needs_by_id)
            cfg.needers_by_item[id].emplace_back(pid, q);
    }

    return cfg;
}
