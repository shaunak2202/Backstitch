#pragma once
#include <vector>

#include "bgr/index.h"

namespace bgr {

enum class LocateMode : uint8_t { Local, Exact };

// Finds the live in-neighbors of deleted node d.
//  Local: CONDA Alg. 4 lines 1-3 (§4.4). GreedySearch from the start node with
//         x_d as the query and width L_d; N'_in(d) = {u in V | d in N_out(u)}.
//         No O(|V|) scan (CONDA §4.1 G3); may miss in-neighbors it does not visit.
//  Exact: scans every node. Tests only.
void locate_in_neighbors(const Index& idx, NodeId d, LocateMode mode, uint32_t L_d, SearchScratch& s,
                         std::vector<NodeId>& out);

}  // namespace bgr
