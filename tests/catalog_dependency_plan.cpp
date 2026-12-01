#include "dunlin/catalog_plan.h"

#include <array>
#include <cassert>
#include <cstdio>
#include <string>
#include <vector>

struct Candidate {
    std::string package;
    std::string version;
    std::vector<dunlin_catalog_key> dependencies;
    bool available = true;
};

static dunlin_catalog_plan_status lookup(void *user, dunlin_catalog_key key,
                                         dunlin_catalog_candidate *result)
{
    auto &snapshot = *static_cast<std::vector<Candidate> *>(user);
    for (const auto &row : snapshot) {
        if (row.package != key.package || row.version != key.version)
            continue;
        if (!row.available)
            return DUNLIN_CATALOG_PLAN_UNAVAILABLE;
        *result = {&row, row.dependencies.size()};
        return DUNLIN_CATALOG_PLAN_OK;
    }
    return DUNLIN_CATALOG_PLAN_UNAVAILABLE;
}

static int dependency(void *, const void *candidate, size_t index, dunlin_catalog_key *result)
{
    const auto &row = *static_cast<const Candidate *>(candidate);
    *result = row.dependencies.at(index);
    return (result->package && result->version) ? 1 : 0;
}

int main()
{
    std::vector<Candidate> snapshot = {
        {"root", "1", {{"left", "1"}, {"right", "1"}}},
        {"left", "1", {{"shared", "1"}}},
        {"right", "1", {{"shared", "1"}}},
        {"shared", "1", {}},
        {"shared", "2", {}},
    };
    std::array<dunlin_catalog_plan_item, 4> items{};
    size_t count = 0;
    dunlin_catalog_key problem{};
    auto plan = [&](size_t capacity = 4) {
        return dunlin_catalog_plan_build({"root", "1"}, lookup, dependency, &snapshot,
                                         items.data(), capacity, &count, &problem);
    };
    assert(plan() == DUNLIN_CATALOG_PLAN_OK && count == 4 && !problem.package);
    assert(items[0].candidate == &snapshot[3] && items[1].candidate == &snapshot[1] &&
           items[2].candidate == &snapshot[2] && items[3].candidate == &snapshot[0]);

    assert(plan(3) == DUNLIN_CATALOG_PLAN_LIMIT && !count && std::string(problem.package) == "right");
    snapshot[2].dependencies = {{"shared", "2"}};
    assert(plan() == DUNLIN_CATALOG_PLAN_CONFLICT && !count &&
           std::string(problem.package) == "shared" && std::string(problem.version) == "2");
    snapshot[2].dependencies = {{"root", "1"}};
    assert(plan() == DUNLIN_CATALOG_PLAN_CYCLE && !count && std::string(problem.package) == "root");
    snapshot[2].dependencies = {{"shared", "1"}, {nullptr, "1"}};
    assert(plan() == DUNLIN_CATALOG_PLAN_INVALID && !count && std::string(problem.package) == "right");
    snapshot[3].available = false;
    assert(plan() == DUNLIN_CATALOG_PLAN_UNAVAILABLE && !count && std::string(problem.package) == "shared");

    std::vector<Candidate> chain;
    chain.reserve(512);
    for (int i = 0; i < 512; i++)
        chain.push_back({std::to_string(i), "1", {}});
    for (size_t i = 0; i + 1 < chain.size(); i++)
        chain[i].dependencies.push_back({chain[i + 1].package.c_str(), "1"});
    std::vector<dunlin_catalog_plan_item> deep(chain.size());
    assert(dunlin_catalog_plan_build({"0", "1"}, lookup, dependency, &chain,
                                     deep.data(), deep.size(), &count, &problem) == DUNLIN_CATALOG_PLAN_OK);
    assert(count == deep.size() && deep.front().candidate == &chain.back() &&
           deep.back().candidate == &chain.front());
    std::puts("PASS independent C++ host, exact dependency-first order, capacity, missing, conflicts and cycles");
}
