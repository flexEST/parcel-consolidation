# Parcel Consolidation

Find the lowest-cost parcel plan for small batches of compatible orders. Give the CLI a dispatch CSV and a carrier's weight tiers. It returns the groupings, each parcel's tariff, and a comparison against shipping everything separately.

Unlike a first-fit packing rule, it can split heavy combinations when the price jump makes two lighter parcels cheaper. The result is exact for the input model, not a carrier quote.

## Run the demo

Build with a C++17 compiler (no dependencies):

```sh
c++ -std=c++17 -O2 -Wall -Wextra -Wpedantic main.cpp -o parcel-plan
./parcel-plan --orders examples/orders.csv --tariffs examples/tariffs.csv
./parcel-plan --orders examples/orders.csv --tariffs examples/tariffs.csv --json
```

The synthetic batch combines six standard orders into two 1,000 g parcels while leaving a fragile parcel, an express order, and a different customer's order separate. The result is five parcels at 2,320 cents versus 3,570 cents separately.

## Inputs and rules

Use UTF-8 CSV with these exact header names and order:

| File | Header |
| --- | --- |
| Orders | `order_id,ship_to_key,service,weight_grams,solo` |
| Tariffs | `service,max_weight_grams,cost_cents` |

- `ship_to_key` should identify a single, already verified delivery address. Use an opaque key rather than exporting address details. Rows must share both this key and `service` to combine.
- Use a unique `order_id` for each indivisible shipping unit. Mark hazardous, fragile, or otherwise incompatible units `solo=true` if they must not share a parcel, or exclude them entirely if carrier rules prohibit them.
- Use integer grams and cents. A tariff tier applies up to and including its weight cap; the first tier that fits is charged. Rates may appear in any row order and must be nondecreasing with weight within each service. All tariffs in one file use the same currency. Package weight is the sum of supplied weights; include any relevant packaging allowance conservatively in those inputs.
- The tool checks CSV shape and references, and rejects overweight units or groups with more than 16 **combinable** orders rather than silently returning a heuristic answer. Validation errors produce exit 1 and no plan.

## Optimality and limits

The objective is lowest price, then fewest parcels. A bitmask DP prices feasible subgroups. For each remaining set it considers every feasible parcel containing its first order, recursing through the remaining set; that breaks permutation symmetry without losing any partition. The worst-case search per compatible group is exponential (roughly O(3ⁿ)), so use it on small dispatch batches. Sorted keys and stable tie-breaking keep re-runs reproducible.

No support for package dimensions, dimensional weight, fill constraints, customs, signatures, surcharges, address validation, delivery windows, or live rates. The plan minimizes the tariff you supplied rather than verifying a label can actually be bought.

## Tests

```sh
python3 -m unittest -v
```

The suite builds the C++ CLI and verifies both reports, constraints, rejected inputs, deterministic row ordering, a greedy counterexample, and 24 small cases checked against independent brute-force partitions.
