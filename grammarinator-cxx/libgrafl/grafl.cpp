// Copyright (c) 2025-2026 Renata Hodovan, Akos Kiss.
//
// Licensed under the BSD 3-Clause License
// <LICENSE.rst or https://opensource.org/licenses/BSD-3-Clause>.
// This file may not be copied, modified, or distributed except
// according to those terms.

#include "afl-fuzz.h"

#include "trimmer.hpp"

#include <grammarinator/runtime.hpp>
#include <grammarinator/tool.hpp>
#include <grammarinator/util/log.hpp>
#include <grammarinator/util/random.hpp>

#include <nlohmann/json.hpp>

#include <xxhash.h>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <memory>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>
#include <unordered_set>
#include <utility>
#include <vector>

#include "grammarinator/config.hpp"

#ifndef GRAMMARINATOR_GENERATOR
#error "GRAMMARINATOR_GENERATOR must be defined"
#endif

using namespace grammarinator::runtime;

// ---- State ------------------------------------------------------------------

namespace {

// Counters of the test cases created by a mutator.
struct mutator_stats {
  size_t emitted{0};  // passed to AFL++ for execution
  size_t discarded{0};  // dropped as too large or as a duplicate
  size_t new_entries{0};  // added to the queue by AFL++
  size_t cov_entries{0};  // added to the queue with new coverage (+cov)
  size_t failed{0};  // attempts that created no test case (another mutator was tried instead)
  std::chrono::steady_clock::duration time{};  // spent on creating the test cases (including failed attempts)
  std::chrono::steady_clock::duration exec_time{};  // spent by AFL++ on the emitted test cases
};

struct grafl_state {
  afl_state_t* afl;

  // Tool specialized for the selected grammar.
  std::unique_ptr<grammarinator::tool::AFLTool<
    grammarinator::tool::DefaultGeneratorFactory<
      GRAMMARINATOR_GENERATOR,
      GRAMMARINATOR_MODEL,
      GRAMMARINATOR_LISTENER>>> tool;

  // Trees
  std::unique_ptr<Individual> current_individual;
  Rule* mutated_tree;

  Rule* current_tree() const { return current_individual ? current_individual->root() : nullptr; }

  // Fuzz buffer
  std::vector<uint8_t> fuzz_buf;
  // Whether fuzz_buf holds the encoding of mutated_tree (i.e., of the last
  // emitted test case), so that post-processing need not decode it.
  bool mutated_tree_emitted;

  // Post-process buffer
  std::string post_process_buf;

  // Fuzz loop planning
  unsigned int fuzz_cnt;

  // Hash of the last emitted mutation result, to recognize it when it becomes
  // a new queue entry.
  XXH64_hash_t fuzz_hash;

  // Per-mutator statistics
  std::map<std::string, mutator_stats> stats;
  std::string fuzz_mutator;  // the mutator that created the last emitted test case
  std::chrono::steady_clock::time_point fuzz_end;  // when the last test case was emitted (if not yet settled)
  std::string stats_file;
  uint64_t stats_interval;  // ms, 0: no statistics
  uint64_t stats_last_write;

  // Trimming
  ContentTrimmer<Rule*, std::vector<uint8_t>, XXH64_hash_t> trimmer;
  size_t trim_step, trim_max_steps;
  std::set<Rule*> trim_init_config;
  std::map<Rule*, std::set<Rule*>> trim_links;
  std::map<ParentRule*, std::vector<Rule*>> trim_saved_children;
  std::set<Rule*> trim_succ_config;
  std::vector<uint8_t> trim_buffer;
  // The test case of the tree encoded in trim_buffer, so that
  // post-processing need not decode it.
  std::string trim_test;
  // The test case of the configuration that the trimmer returns next.
  std::string trim_next_test;
};

// ---- Helpers ------------------------------------------------------------

static constexpr size_t default_buffer_size = 1 * 1024 * 1024;

static unsigned int env_u32(const char* k, unsigned int dflt) {
  if (const char* v = std::getenv(k)) {
    char* endptr = nullptr;
    errno = 0;
    unsigned long x = std::strtoul(v, &endptr, 10);
    if (endptr == v || errno != 0) {
      return dflt;
    }
    return x ? static_cast<unsigned int>(x) : dflt;
  }
  return dflt;
}

static size_t env_size(const char* k, size_t dflt) {
  if (const char* v = std::getenv(k)) {
    char* endptr = nullptr;
    errno = 0;
    unsigned long long x = std::strtoull(v, &endptr, 10);
    if (endptr == v || *endptr != '\0' || errno != 0 || std::strchr(v, '-')) {
      return dflt;
    }
    return static_cast<size_t>(x);
  }
  return dflt;
}

static bool env_bool(const char* k, bool dflt) {
  if (const char* v = std::getenv(k)) {
    std::string s(v);
    for (auto &c : s) c = static_cast<char>(std::tolower(c));
    return s == "1" || s == "true" || s == "yes";
  }
  return dflt;
}

static void trim(std::string& s) {
  auto not_space = [](unsigned char c) { return !std::isspace(c); };

  s.erase(s.begin(), std::find_if(s.begin(), s.end(), not_space));
  s.erase(std::find_if(s.rbegin(), s.rend(), not_space).base(), s.end());
}

static std::unordered_set<std::string> env_str_set(const char* k) {
  std::unordered_set<std::string> set;
  if (const char* v = std::getenv(k)) {
    std::stringstream ss(v);
    std::string item;
    while (std::getline(ss, item, ',')) {
      trim(item);
      if (!item.empty()) {
        set.emplace(item);
      }
    }
  }
  return set;
}

// Time elapsed since the start of fuzzing (in ms, as in the names of the
// queue entries).
static uint64_t run_time(const grafl_state* st) {
  uint64_t now = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
  return st->afl->start_time ? now + st->afl->prev_run_time - st->afl->start_time : 0;
}

// Charge the time elapsed since the last test case was emitted to its mutator:
// AFL++ spent it on executing the test case (and on saving it, if it became a
// new queue entry).
static void settle_exec_time(grafl_state* st) {
  if (st->fuzz_end != std::chrono::steady_clock::time_point{}) {
    st->stats[st->fuzz_mutator].exec_time += std::chrono::steady_clock::now() - st->fuzz_end;
    st->fuzz_end = {};
  }
}

// Append the current counters of every mutator to the statistics file.
static void write_stats(grafl_state* st) {
  if (st->stats_interval == 0) {
    return;
  }
  bool new_file = !std::filesystem::exists(st->stats_file);
  std::ofstream file(st->stats_file, std::ios::app);
  if (new_file) {
    file << "time,total_execs,mutator,emitted,discarded,new_entries,cov_entries,failed,time_ms,exec_ms\n";
  }
  uint64_t time = run_time(st);
  for (const auto& [mutator, stats] : st->stats) {
    file << time << ',' << st->afl->fsrv.total_execs << ',' << mutator << ',' << stats.emitted << ',' << stats.discarded << ','
         << stats.new_entries << ',' << stats.cov_entries << ',' << stats.failed << ','
         << std::chrono::duration_cast<std::chrono::milliseconds>(stats.time).count() << ','
         << std::chrono::duration_cast<std::chrono::milliseconds>(stats.exec_time).count() << '\n';
  }
  st->stats_last_write = time;
}

template <typename T>
static void assign_and_shrink_buffer_if_needed(std::vector<uint8_t>& buffer, T first, T last) {
  buffer.assign(first, last);
  if (buffer.capacity() > default_buffer_size && buffer.size() <= default_buffer_size) {
    buffer.shrink_to_fit();
  }
}

}  // anonymous namespace

// ---- AFL API functions------------------------------------------------------

/**
 * This method is called when AFL++ starts up and is used to seed RNG and set
 * up buffers and state.
 */
extern "C"
void* afl_custom_init(afl_state_t* afl, unsigned int seed) {
  grammarinator::util::random_engine.seed(seed);

  auto* st = new grafl_state();
  st->afl = afl;
  st->afl->afl_env.afl_post_process_keep_original = 1;
  st->fuzz_cnt = 0;
  st->fuzz_hash = 0;
  st->trim_step = 0;
  st->mutated_tree = nullptr;
  st->mutated_tree_emitted = false;

  // Buffers
  st->fuzz_buf.resize(default_buffer_size);

  // Env config (all GRAFL_*)
  const unsigned int max_depth = env_u32("GRAFL_MAX_DEPTH", 0);
  const unsigned int max_tokens = env_u32("GRAFL_MAX_TOKENS", 0);
  const unsigned int memo_size = env_u32("GRAFL_MEMO_SIZE", 0);
  const bool random_mut = env_bool("GRAFL_RANDOM_MUTATORS", true);
  const std::unordered_set<std::string> allowlist = env_str_set("GRAFL_ALLOWLIST");
  const std::unordered_set<std::string> blocklist = env_str_set("GRAFL_BLOCKLIST");
  st->stats_interval = env_size("GRAFL_STATS_INTERVAL", 60) * 1000;  // 0: no statistics
  st->stats_file = std::string(reinterpret_cast<const char*>(afl->out_dir)) + "/grafl_stats.csv";
  st->stats_last_write = 0;
  st->trim_max_steps = env_u32("GRAFL_MAX_TRIM_STEPS", 200);

  WeightedModel::AltMap weights;
  WeightedModel::QuantMap probs;

  if (const char* weights_path = std::getenv("GRAFL_WEIGHTS")) {
    JsonWeightLoader().load(weights_path, weights, probs);
  }

  static const GRAMMARINATOR_TREECODEC treeCodec;
  RuleSize rule_size = RuleSize(
    max_depth > 0 ? max_depth : RuleSize::max().depth,
    max_tokens > 0 ? max_tokens : RuleSize::max().tokens
  );

  std::vector<Rule* (*)(Rule*)> transformers{GRAMMARINATOR_TRANSFORMERS};

  grammarinator::tool::DefaultGeneratorFactory<GRAMMARINATOR_GENERATOR, GRAMMARINATOR_MODEL, GRAMMARINATOR_LISTENER> factory(weights, probs);
  st->tool = std::make_unique<grammarinator::tool::AFLTool<grammarinator::tool::DefaultGeneratorFactory<GRAMMARINATOR_GENERATOR, GRAMMARINATOR_MODEL, GRAMMARINATOR_LISTENER>>>(
    factory, GRAMMARINATOR_GENERATOR::_default_rule, rule_size,
    random_mut, allowlist, blocklist,
    transformers, GRAMMARINATOR_SERIALIZER,
    memo_size, treeCodec, st->stats_interval != 0
  );

  return st;
}

/**
 * The last method to be called, deinitializing the state.
 */
extern "C"
void afl_custom_deinit(void* data) {
  auto* st = static_cast<grafl_state*>(data);
  if (!st) {
    return;
  }
  settle_exec_time(st);
  write_stats(st);
  delete st->mutated_tree;
  delete st;
}

/**
 * When a queue entry is selected to be fuzzed, afl-fuzz selects the number of
 * fuzzing attempts with this input based on a few factors. If, however, the
 * custom mutator wants to set this number instead on how often it is called
 * for a specific queue entry, use this function. This function is most useful
 * if AFL_CUSTOM_MUTATOR_ONLY is not used.
 */
// Use AFL's fuzz count metric, but avoid incrementing it in case of new founds.
extern "C"
unsigned int afl_custom_fuzz_count(void* data, const unsigned char*, size_t) {
  auto* st = static_cast<grafl_state*>(data);
  return st->afl->stage_max;
}

/**
 * This method determines whether AFL++ should fuzz the current queue entry or
 * not: all defined custom mutators as well as all AFL++'s mutators.
 */
extern "C"
unsigned char afl_custom_queue_get(void* data, const unsigned char* filename) {
  auto* st = static_cast<grafl_state*>(data);
  settle_exec_time(st);
  if (!filename) {
    return 0;
  }
  std::string fn = reinterpret_cast<const char*>(filename);

  // Read encoded tree from file.
  std::vector<uint8_t> encoded_tree;
  std::error_code ec;
  auto fsize = std::filesystem::file_size(fn, ec);
  if (ec) {
    return 0;
  }

  FILE* f = std::fopen(fn.c_str(), "rb");
  if (!f) {
    return 0;
  }
  encoded_tree.resize(fsize);
  size_t n = std::fread(encoded_tree.data(), 1, encoded_tree.size(), f);
  std::fclose(f);
  if (n != encoded_tree.size()) {
    return 0;
  }

  // Build tree from the encoded representation
  Rule* root = st->tool->decode(encoded_tree.data(), encoded_tree.size());
  if (!root) {
    return 0;
  }

  st->current_individual = std::make_unique<Individual>(root);

  // Save seed corpus entries to the tree pool when they are first processed.
  if (st->afl->queue_cur && st->afl->queue_cur->depth == 1) {
    st->tool->save_tree(root);
  }
  return 1;
}

/**
 * This method is called after adding a new test case to the queue. If the
 * contents of the file was changed, return True, False otherwise.
 */
// If the new queue entry is the last emitted mutation result, count it for the
// mutator that created it.
extern "C"
unsigned char afl_custom_queue_new_entry(void* data, const unsigned char* filename_new_queue, const unsigned char*) {
  auto* st = static_cast<grafl_state*>(data);
  if (!st->stats_interval) {
    return 0;
  }
  std::ifstream file(reinterpret_cast<const char*>(filename_new_queue), std::ios::binary);
  std::vector<char> content((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
  if (!content.empty() && XXH3_64bits(content.data(), content.size()) == st->fuzz_hash) {
    auto& stats = st->stats[st->fuzz_mutator];
    stats.new_entries++;
    if (std::strstr(reinterpret_cast<const char*>(filename_new_queue), ",+cov")) {
      stats.cov_entries++;
    }
  }
  return 0;
}

/**
 * If this function is present, no splicing target is passed to the fuzz
 * function. This saves time if splicing data is not needed by the custom
 * fuzzing function. This function is never called, just needs to be
 * present to activate.
 */
// Note: we don't use the donor provided by AFL, since its a raw source
// instead of a tree representation that would be very expensive to parse.
extern "C"
void afl_custom_splice_optout(void *data) {
}

/**
 * This method performs your custom mutations on a given input. The add_buf is
 * the contents of another queue item that can be used for splicing - or
 * anything else - and can also be ignored. If you are not using this
 * additional data then define splice_optout (see above). This function is
 * optional. Returning a length of 0 is valid and is interpreted as skipping
 * this one mutation result. For non-Python: the returned output buffer is
 * under your memory management!
 */
extern "C"
size_t afl_custom_fuzz(void* data, unsigned char*, size_t,
                       unsigned char** out_buf, unsigned char* add_buf,
                       size_t add_buf_size, size_t max_size) {
  auto* st = static_cast<grafl_state*>(data);
  settle_exec_time(st);
  if (!st->current_tree()) {
    *out_buf = nullptr;
    return 0;
  }

  if (st->stats_interval && run_time(st) >= st->stats_last_write + st->stats_interval) {
    write_stats(st);
  }

  auto start = st->stats_interval ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
  st->mutated_tree_emitted = false;
  delete st->mutated_tree;
  // The clone of the current individual shares its annotations.
  std::unique_ptr<Individual> mutated_individual(st->current_individual->clone(false));
  st->mutated_tree = mutated_individual->root();
  auto mutated_tree = st->tool->mutate(mutated_individual.get());
  for (auto& [mutator, failures] : st->tool->mutator_failures) {
    if (failures) {
      st->stats[mutator].failed += failures;
      failures = 0;
    }
  }

  // Charge every attempted mutator with its own time, and the mutator of the
  // result also with the rest (cloning the input, encoding the result).
  auto attempts_time = std::chrono::steady_clock::duration::zero();
  for (auto& [mutator, time] : st->tool->mutator_time) {
    if (time != std::chrono::steady_clock::duration::zero()) {
      st->stats[mutator].time += time;
      attempts_time += time;
      time = std::chrono::steady_clock::duration::zero();
    }
  }
  if (!mutated_tree) {
    return 0;
  }
  st->mutated_tree = mutated_tree;
  auto charge_rest = [&] { st->stats[st->tool->last_mutator].time += std::chrono::steady_clock::now() - start - attempts_time; };

  std::vector<uint8_t> out = st->tool->encode(st->mutated_tree);
  size_t n = out.size();
  if (n == 0 || n > max_size) {
    if (st->stats_interval) {
      st->stats[st->tool->last_mutator].discarded++;
      charge_rest();
    }
    return 0;
  }

  if (!st->tool->memoize_test(out.data(), out.size())) {
    if (st->stats_interval) {
      st->stats[st->tool->last_mutator].discarded++;
      charge_rest();
    }
    // TODO: memo size is missing from the next message but it's only available from Tool.
    GRAMMARINATOR_LOG_DEBUG("Mutation attempt: already generated among the last N unique test cases");
    GRAMMARINATOR_LOG_TRACE("Duplicate test case: {}", st->tool->serializer(st->mutated_tree));
    return 0;
  }

  st->fuzz_cnt++;
  if (st->stats_interval) {
    st->fuzz_hash = XXH3_64bits(out.data(), out.size());
    st->fuzz_mutator = st->tool->last_mutator;
    st->stats[st->fuzz_mutator].emitted++;
  }
  st->fuzz_buf = std::move(out);
  *out_buf = st->fuzz_buf.data();
  st->mutated_tree_emitted = true;
  if (st->stats_interval) {
    charge_rest();
    st->fuzz_end = std::chrono::steady_clock::now();
  }
  return n;
}

/**
 * This method is called at the start of each trimming operation and receives
 * the initial buffer. It should return the amount of iteration steps possible
 * on this input (e.g., if your input has n elements and you want to remove
 * them one by one, return n, if you do a binary search, return log(n), and
 * so on).
 *
 * If your trimming algorithm doesn't allow to determine the amount of
 * (remaining) steps easily (esp. while running), then you can alternatively
 * return 1 here and always return 0 in post_trim until you are finished and
 * no steps remain. In that case, returning 1 in post_trim will end the
 * trimming routine. The whole current index/max iterations stuff is only used
 * to show progress.
 */
extern "C"
int afl_custom_init_trim(void* data, unsigned char* buf, size_t size) {
  auto st = static_cast<grafl_state*>(data);

  if (!st->current_tree()) {
    // This happens if custom trim is used from afl-tmin.
    st->current_individual = std::make_unique<Individual>(st->tool->decode(buf, size));
  }
  st->trim_step = 1;

  // collect information about the quantified nodes:
  // the nodes themselves,
  // the ancestor-descendant relationships between them, and
  // their position among the children of their quantifier parent nodes
  st->trim_init_config.clear();
  st->trim_links.clear();
  st->trim_saved_children.clear();

  auto collector = [st](const auto& self, Rule* node, Rule* quantified_ancestor = nullptr) -> void {
    if (node->type == Rule::RuleType::UnparserRuleQuantifiedType) {
      st->trim_init_config.insert(node);
      if (quantified_ancestor) {
        st->trim_links[quantified_ancestor].insert(node);
      }
      quantified_ancestor = node;
      st->trim_saved_children.try_emplace(node->parent, node->parent->children);
    }
    if (node->type != Rule::RuleType::UnlexerRuleType) {
      auto node_as_parent = static_cast<ParentRule*>(node);
      for (auto child : node_as_parent->children)
        self(self, child, quantified_ancestor);
    }
  };
  collector(collector, st->current_tree());

  st->trim_succ_config = st->trim_init_config;

  // define the serializer
  // first, temporarily but actually remove the quantified nodes from the tree
  // thus hiding it from the serializer,
  // then, after the serializer finished, reset the tree to contain all the initial quantified nodes
  // (!!! all this is done by messing with the internals of the tree, not using API methods !!!)
  auto serializer = [st](const std::set<Rule*>& trimmed_config) {
    std::set<Rule*> removed_config;
    std::set_difference(st->trim_init_config.begin(), st->trim_init_config.end(),
                        trimmed_config.begin(), trimmed_config.end(),
                        std::inserter(removed_config, removed_config.end()));
    std::set<ParentRule*> removed_parents;
    for (auto removed_node : removed_config) {
      // DANGER: we don't delete these nodes, nor do we set their parent to nullptr
      removed_node->parent->children.erase(std::find(removed_node->parent->children.begin(),
                                                     removed_node->parent->children.end(), removed_node));
      removed_parents.insert(removed_node->parent);
    }
    auto out_vec = st->tool->encode(st->current_tree());
    // The trimmer calls this serializer in advance, while preparing its next
    // step (in init and post), possibly for several configurations, skipping
    // those whose buffer has already been tried. The last call is always for
    // the configuration whose buffer trim() returns next, so the test case of
    // that buffer is the one that remains.
    st->trim_next_test = st->tool->serializer(st->current_tree());
    for (auto removed_parent : removed_parents) {
      // DANGER: another black magic, we reset the children to a saved state
      removed_parent->children = st->trim_saved_children.at(removed_parent);
    }
    return out_vec;
  };

  GRAMMARINATOR_LOG_TRACE("INIT TRIM [{}]: {}...", st->trim_init_config.size(), st->tool->serializer(st->current_tree()));

  // define the hasher
  auto hasher = [](const std::vector<uint8_t>& s) { return XXH3_64bits(s.data(), s.size()); };
  return st->trimmer.init(st->trim_init_config, serializer, hasher, st->trim_links);
}

/**
 * This method is called for each trimming operation. It doesn't have any
 * arguments because there is already the initial buffer from init_trim and we
 * can memorize the current state in the data variables. This can also save
 * reparsing steps for each iteration. It should return the trimmed input
 * buffer.
 */
extern "C"
size_t afl_custom_trim(void* data, unsigned char** out_buf) {
  auto st = static_cast<grafl_state*>(data);

  const auto& s = st->trimmer.trim();
  size_t len = s.size();
  GRAMMARINATOR_LOG_TRACE("TRIM #{} [{}]", st->trim_step, st->trimmer.recall().size());

  // return trim_buffer via out_buffer, and the length of the data in trim_buffer
  assign_and_shrink_buffer_if_needed(st->trim_buffer, s.begin(), s.end());
  if (len == 0 && st->trim_buffer.empty()) {
    st->trim_buffer.resize(1);
  }
  *out_buf = st->trim_buffer.data();
  // post_trim already serializes the next configuration, while AFL++ may still
  // post-process this buffer after it (when it saves it as a new queue entry).
  st->trim_test = st->trim_next_test;
  return len;
}

/**
 * This method is called after each trim operation to inform you if your
 * trimming step was successful or not (in terms of coverage). If you receive
 * a failure here, you should reset your input to the last known good state.
 * In any case, this method must return the next trim iteration index (from 0
 * to the maximum amount of steps you returned in init_trim).
 */
extern "C"
int afl_custom_post_trim(void* data, unsigned char success) {
  auto st = static_cast<grafl_state*>(data);

  if (success) {
    GRAMMARINATOR_LOG_TRACE("POST TRIM #{} [{}]: success!", st->trim_step, st->trimmer.recall().size());
    st->trim_succ_config = st->trimmer.recall();
  }

  int post_result;
  if (st->trim_step >= st->trim_max_steps) {
    GRAMMARINATOR_LOG_TRACE("POST TRIM #{}: step limit reached", st->trim_step);
    post_result = 1;
  } else {
    post_result = st->trimmer.post(success);
    if (post_result > 0) {
      GRAMMARINATOR_LOG_TRACE("POST TRIM #{}: completed", st->trim_step);
    } else
      st->trim_step++;
  }
  if (post_result > 0) {
    // end of trimming, commit changes (which have been only in the form of configurations, until now) to the tree
    std::set<Rule*> removed_config;
    std::set_difference(st->trim_init_config.begin(), st->trim_init_config.end(),
                        st->trim_succ_config.begin(), st->trim_succ_config.end(),
                        std::inserter(removed_config, removed_config.end()));
    for (auto removed_node : removed_config)
      removed_node->remove(); // first, detach all removed nodes from their parents
    for (auto removed_node : removed_config)
      delete removed_node; // only delete nodes once all of them are detached: this way the order of deletion does not matter
    st->current_individual->reset_annotations();
    GRAMMARINATOR_LOG_INFO("POST TRIM [{}->{}]: {}", st->trim_init_config.size(), st->trim_succ_config.size(), st->tool->serializer(st->current_tree()));

    // Save the trimmed tree to SubTreePopulation.
    st->tool->save_tree(st->current_tree());
  }
  return post_result;
}

// This is only used from afl-tmin at the very first execution to create executable test case from
// the encoded tree representation.
extern "C"
size_t afl_custom_post_process(void *data, unsigned char *buf, size_t buf_size, unsigned char **out_buf) {
  auto* st = static_cast<grafl_state*>(data);

  // The last emitted test case is still at hand as a tree, and the test case
  // of the last trimmed buffer has been serialized while trimming, any other
  // buffer (e.g., a seed, or a synced entry) is decoded.
  bool emitted = st->mutated_tree_emitted && buf_size == st->fuzz_buf.size()
                 && std::memcmp(buf, st->fuzz_buf.data(), buf_size) == 0;
  bool trimmed = !emitted && buf_size > 0 && buf_size == st->trim_buffer.size()
                 && std::memcmp(buf, st->trim_buffer.data(), buf_size) == 0;
  Rule* root = emitted ? st->mutated_tree : trimmed ? nullptr : st->tool->decode(buf, buf_size);
  if (root || trimmed) {
    std::string out = trimmed ? st->trim_test : st->tool->serializer(root);
    GRAMMARINATOR_LOG_TRACE("# {}. test:\n{}\n----------------------\n", st->fuzz_cnt, out);
    if (!emitted) {
      delete root;
    }

    if (out.size() > st->afl->max_length) {
      GRAMMARINATOR_LOG_WARN("Post-processed test case is larger than max_length ({} > {}). Skipping it.", out.size(), st->afl->max_length);
      *out_buf = nullptr;
      return 0;
    }

    st->post_process_buf = std::move(out);
    *out_buf = reinterpret_cast<unsigned char*>(st->post_process_buf.data());
    return st->post_process_buf.size();
  }

  *out_buf = buf;
  return buf_size;
}

/**
 * This method is called after a new queue entry, crash or timeout is
 * discovered if compiled with INTROSPECTION. The custom mutator can then
 * return a string (const char *) that reports the exact mutations used.
 */
extern "C"
const char* afl_custom_introspection(void* data) {
  auto* st = static_cast<grafl_state*>(data);
  return st->tool->last_mutator.c_str();
}

/**
 * When this function is called, it shall describe the current test case,
 * generated by the last mutation. This will be called, for example, to name
 * the written test case file after a crash occurred. Using it can help to
 * reproduce crashing mutations.
 */
extern "C"
const char *afl_custom_describe(void *data, size_t max_description_len) {
  auto* st = static_cast<grafl_state*>(data);
  if (!st || st->tool->last_mutator.empty()) {
    return "grafl"; // fallback, if there is not mutator name set.
  }

  // AFL++ expects a null-terminated string, truncated if too long.
  if (st->tool->last_mutator.size() >= max_description_len) {
    st->tool->last_mutator.resize(max_description_len - 1);
  }

  return st->tool->last_mutator.c_str();
}
