#include <algorithm>
#include <charconv>
#include <cstdint>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <limits>
#include <map>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace {
using Amount = std::int64_t;
using Mask = std::uint32_t;
using Row = std::vector<std::string>;
constexpr size_t max_items = 16;
constexpr Amount max_value = 1'000'000'000;
constexpr Amount infinity = std::numeric_limits<Amount>::max();

std::string quote(std::string_view s) {
    std::string result = "\"";
    constexpr char hex[] = "0123456789abcdef";
    for (unsigned char c : s) {
        if (c == '"' || c == '\\') {
            result += '\\'; result += static_cast<char>(c);
        } else if (c < 32 || c == 127) {
            result += "\\u00"; result += hex[c/16]; result += hex[c%16];
        } else result += static_cast<char>(c);
    }
    return result + '"';
}

class Csv {
    std::istream &input;
    size_t line_ = 1;
public:
    size_t start = 1;
    explicit Csv(std::istream &source) : input(source) {}
    bool read(Row &row) {
        start = line_;
        row.clear();
        enum { fresh, plain, quoted, closed } state = fresh;
        std::string field;
        bool started = false;
        while (true) {
            int c = input.get();
            if (c < 0 && input.bad()) throw std::runtime_error("read failure");
            if (!started && c < 0) return false;
            started = true;
            if (c == '\r' && input.peek() == '\n') { input.get(); c = '\n'; }
            if (c == '\n') ++line_;
            if (state == quoted) {
                if (c < 0) throw std::runtime_error("unterminated quoted field");
                if (c == '"') state = closed;
                else field += static_cast<char>(c);
            } else if (state == closed && c == '"') { field += '"'; state = quoted; }
            else if (c == ',' || c == '\n' || c < 0) {
                row.push_back(std::move(field));
                field.clear();
                state = fresh;
                if (c != ',') return true;
            } else if (state == fresh && c == '"') state = quoted;
            else {
                if (state == closed || c == '"' || c == '\r')
                    throw std::runtime_error("invalid quoting");
                field += static_cast<char>(c);
                state = plain;
            }
            if (field.size() > 4096 || row.size() > 5)
                throw std::runtime_error("record exceeds field or column limit");
        }
    }
};

template<typename Fn>
void read_rows(std::istream &input, const std::string &label, const Row &header, Fn fn) {
    Csv csv(input);
    Row row;
    try {
        if (input.peek() == 0xef) {
            char bom[3]{};
            input.read(bom,3);
            if (std::string_view(bom,3) != "\xef\xbb\xbf")
                throw std::runtime_error("invalid UTF-8 BOM");
        }
        if (!csv.read(row) || row != header)
            throw std::runtime_error("invalid CSV header, see README for required column order");
        for (size_t n = 0; csv.read(row); ++n) {
            if (n == 10000) throw std::runtime_error("more than 10000 records");
            if (row.size() != header.size()) throw std::runtime_error("wrong number of columns");
            for (const auto &field : row)
                if (field.empty() || field.find_first_not_of(" \t\r\n") == std::string::npos)
                    throw std::runtime_error("empty field");
            fn(row);
        }
    } catch (const std::exception &e) {
        throw std::runtime_error(label + " line " + std::to_string(csv.start) + ": " + e.what());
    }
}

Amount number(std::string_view field, Amount min, std::string_view name) {
    Amount result = -1;
    const auto parsed = std::from_chars(field.data(),field.data()+field.size(),result);
    if (parsed.ec != std::errc{} || parsed.ptr != field.data()+field.size() ||
        result < min || result > max_value) {
        throw std::runtime_error(std::string(name) + " must be an integer in [" +
                                 std::to_string(min) + ", 1000000000]");
    }
    return result;
}

struct Tier { Amount max_weight, cost; };
using Tariffs = std::map<std::string,std::vector<Tier>>;
Tariffs tariffs(std::istream &input) {
    Tariffs result;
    read_rows(input,"tariffs",{"service","max_weight_grams","cost_cents"},[&](const Row &r) {
        result[r[0]].push_back({number(r[1],1,"max_weight_grams"),number(r[2],0,"cost_cents")});
    });
    if (result.empty()) throw std::runtime_error("no tariffs");
    for (auto &[service,tiers] : result) {
        std::sort(tiers.begin(),tiers.end(),[](auto a,auto b) { return a.max_weight < b.max_weight; });
        for (size_t i = 1; i < tiers.size(); ++i) {
            if (tiers[i-1].max_weight == tiers[i].max_weight) throw std::runtime_error("duplicate weight tier for " + quote(service));
            if (tiers[i-1].cost > tiers[i].cost) throw std::runtime_error("decreasing tier price for " + quote(service));
        }
    }
    return result;
}

struct Item { std::string id; Amount weight; bool solo; };
using GroupKey = std::pair<std::string,std::string>;
using Groups = std::map<GroupKey,std::vector<Item>>;
Groups groups(std::istream &input) {
    Groups result;
    std::set<std::string> seen;
    read_rows(input,"orders",{"order_id","ship_to_key","service","weight_grams","solo"},[&](const Row &r) {
        if (!seen.insert(r[0]).second) throw std::runtime_error("duplicate order_id");
        if (r[4] != "true" && r[4] != "false") throw std::runtime_error("solo must be true or false");
        result[{r[1],r[2]}].push_back({r[0],number(r[3],1,"weight_grams"),r[4] == "true"});
    });
    if (result.empty()) throw std::runtime_error("no orders");
    return result;
}

std::optional<Amount> price(const std::vector<Tier> &tiers, Amount weight) {
    auto tier = std::lower_bound(tiers.begin(),tiers.end(),weight,[](auto t,auto w){return t.max_weight < w;});
    if (tier == tiers.end()) return std::nullopt;
    return tier->cost;
}
struct Parcel { Row ids; Amount weight, cost; };
struct Plan { GroupKey key; std::vector<Parcel> parcels; Amount baseline=0, cost=0; };
struct Choice { Amount cost=infinity; size_t count=0; Mask parcel=0; };

Plan optimize(GroupKey key, std::vector<Item> items, const std::vector<Tier> &tiers) {
    Plan result{key,{},0,0};
    std::sort(items.begin(),items.end(),[](const auto &a,const auto &b){return a.id < b.id;});
    std::vector<Item> regular;
    for (const auto &item : items) {
        auto cost = price(tiers,item.weight);
        if (!cost) throw std::runtime_error("order " + quote(item.id) + " exceeds service weight limit");
        result.baseline += *cost;
        if (item.solo) {
            result.parcels.push_back({{item.id},item.weight,*cost});
            result.cost += *cost;
        } else regular.push_back(item);
    }
    if (regular.size() > max_items)
        throw std::runtime_error("destination/service " + quote(key.first) + "/" + quote(key.second) +
                                 " has more than 16 combinable orders; no exact plan returned");

    const Mask limit = Mask{1} << regular.size();
    std::vector<Amount> weights(limit,0);
    std::vector<std::optional<Amount>> costs(limit);
    std::map<Mask,size_t> index;
    for (size_t i=0; i<regular.size(); ++i) index[Mask{1}<<i] = i;
    for (Mask mask = 1; mask < limit; ++mask) {
        Mask low = mask & (0u-mask);
        weights[mask] = weights[mask^low] + regular[index.at(low)].weight;
        costs[mask] = price(tiers,weights[mask]);
    }
    std::vector<Choice> dp(limit);
    dp[0] = {0,0,0};
    for (Mask state = 1; state < limit; ++state) {
        Mask low = state & (0u-state);
        const Mask rest = state ^ low;
        for (Mask sub = rest; ; sub = (sub-1) & rest) {
            Mask package = sub | low;
            if (costs[package]) {
                const auto &prior = dp[state ^ package];
                if (prior.cost != infinity) {
                    Amount cost = prior.cost + *costs[package];
                    size_t count = prior.count + 1;
                    auto &cur = dp[state];
                    if (cost < cur.cost || (cost == cur.cost && (count < cur.count ||
                        (count == cur.count && package < cur.parcel)))) {
                        cur = {cost,count,package};
                    }
                }
            }
            if (!sub) break;
        }
    }
    Mask state = limit-1;
    result.cost += dp[state].cost;
    while (state) {
        Mask package = dp[state].parcel;
        Row ids;
        for (size_t i=0; i<regular.size(); ++i)
            if (package & (Mask{1}<<i)) ids.push_back(regular[i].id);
        result.parcels.push_back({std::move(ids),weights[package],*costs[package]});
        state ^= package;
    }
    std::sort(result.parcels.begin(),result.parcels.end(),[](const auto &a,const auto &b){return a.ids < b.ids;});
    return result;
}

std::string ids(const Row &ids) {
    std::string result = "[";
    for (const auto &id : ids) {
        if (result.size()>1) result += ',';
        result += quote(id);
    }
    return result + ']';
}
void emit(const std::vector<Plan> &plans, bool machine) {
    Amount baseline = 0, total = 0;
    size_t count = 0;
    for (const auto &p : plans) { baseline += p.baseline; total += p.cost; count += p.parcels.size(); }
    if (machine) {
        std::cout << "{\"baseline_cents\":" << baseline << ",\"total_cents\":" << total
                  << ",\"savings_cents\":" << baseline-total << ",\"parcel_count\":" << count << ",\"groups\":[";
        bool first = true;
        for (const auto &p : plans) {
            if (!first) std::cout << ',';
            first = false;
            std::cout << "{\"ship_to_key\":" << quote(p.key.first) << ",\"service\":" << quote(p.key.second)
                      << ",\"baseline_cents\":" << p.baseline << ",\"total_cents\":" << p.cost << ",\"parcels\":[";
            bool head = true;
            for (const auto &box : p.parcels) {
                if (!head) std::cout << ',';
                head = false;
                std::cout << "{\"order_ids\":" << ids(box.ids) << ",\"weight_grams\":" << box.weight
                          << ",\"cost_cents\":" << box.cost << '}';
            }
            std::cout << "]}";
        }
        std::cout << "]}\n";
    } else {
        std::cout << count << " parcels: " << total << " cents vs " << baseline
                  << " cents separately; save " << baseline-total << " cents\n";
        for (const auto &p : plans) {
            std::cout << quote(p.key.first) << " / " << quote(p.key.second) << ":\n";
            for (const auto &box : p.parcels)
                std::cout << "  " << ids(box.ids) << "  " << box.weight << " g  " << box.cost << " cents\n";
        }
    }
}
}

int main(int argc,char **argv) {
    try {
        std::map<std::string,std::string> paths;
        bool machine = false;
        for (int i=1; i<argc; ++i) {
            std::string flag = argv[i];
            if (flag == "--help") {
                std::cout << "usage: parcel-plan --orders orders.csv --tariffs tariffs.csv [--json]\n";
                return 0;
            }
            if (flag == "--json" && !machine) {machine = true; continue;}
            if ((flag != "--orders" && flag != "--tariffs") || i+1 == argc || paths.count(flag))
                throw std::runtime_error("unexpected or incomplete option; see --help");
            paths[flag] = argv[++i];
        }
        if (paths.size() != 2) throw std::runtime_error("specify --orders and --tariffs");
        std::ifstream rate_file(paths.at("--tariffs"),std::ios::binary);
        std::ifstream order_file(paths.at("--orders"),std::ios::binary);
        if (!rate_file || !order_file) throw std::runtime_error("could not open orders or tariffs CSV");
        const auto rates = tariffs(rate_file);
        auto grouped = groups(order_file);
        std::vector<Plan> plans;
        for (auto &[key,items] : grouped) {
            auto rate = rates.find(key.second);
            if (rate == rates.end()) throw std::runtime_error("unknown service " + quote(key.second));
            plans.push_back(optimize(key,std::move(items),rate->second));
        }
        emit(plans,machine);
        return std::cout ? 0 : 1;
    } catch (const std::exception &e) {
        std::cerr << "parcel-plan: " << e.what() << '\n';
        return 1;
    }
}
