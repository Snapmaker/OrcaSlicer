#include "MinimumSpanningTree.hpp"

#include <algorithm>
#include <cstddef>
#include <iterator>
#include <utility>
#include <vector>
#include "libslic3r.h"

namespace Slic3r
{

#define unscale_(val) ((val) * SCALING_FACTOR)

inline double dot_with_unscale(const Point a, const Point b)
{
    return unscale_(a(0)) * unscale_(b(0)) + unscale_(a(1)) * unscale_(b(1));
}

inline double vsize2_with_unscale(const Point pt)
{
    return dot_with_unscale(pt, pt);
}

MinimumSpanningTree::MinimumSpanningTree(std::vector<Point> vertices) : adjacency_graph(prim(std::move(vertices))) {}

auto MinimumSpanningTree::prim(std::vector<Point> vertices) const -> AdjacencyGraph_t
{
    AdjacencyGraph_t result;
    if (vertices.empty())
        return result;
    if (vertices.size() == 1) {
        result[vertices.front()];
        return result;
    }
    result.reserve(vertices.size());

    // OrcaSlicer #17251: keep distances and parents indexed by the original vertex.
    // Only the active candidate indices move as the tree grows from vertex zero.
    std::vector<coordf_t> distance_sq(vertices.size());
    std::vector<size_t>   parent(vertices.size(), 0);
    std::vector<size_t>   candidates;
    candidates.reserve(vertices.size() - 1);
    for (size_t i = 1; i < vertices.size(); ++i) {
        distance_sq[i] = vsize2_with_unscale(vertices[i] - vertices.front());
        candidates.push_back(i);
    }

    while (!candidates.empty()) {
        // Equal distances must be resolved by coordinates, independent of the swap below.
        size_t best = 0;
        for (size_t i = 1; i < candidates.size(); ++i) {
            const size_t a = candidates[i];
            const size_t b = candidates[best];
            if (distance_sq[a] != distance_sq[b] ? distance_sq[a] < distance_sq[b] : vertices[a] < vertices[b])
                best = i;
        }
        const size_t closest = candidates[best];
        candidates[best]     = candidates.back();
        candidates.pop_back();

        const Point& point = vertices[closest];
        const Point& other = vertices[parent[closest]];
        result[point].push_back({point, other});
        result[other].push_back({other, point});

        // Retain the first parent on an equal distance to preserve branch and neighbour order.
        for (const size_t i : candidates) {
            const coordf_t d = vsize2_with_unscale(point - vertices[i]);
            if (d < distance_sq[i]) {
                distance_sq[i] = d;
                parent[i]      = closest;
            }
        }
    }
    return result;
}

std::vector<Point> MinimumSpanningTree::adjacent_nodes(Point node) const
{
    std::vector<Point> result;
    AdjacencyGraph_t::const_iterator adjacency_entry = adjacency_graph.find(node);
    if (adjacency_entry != adjacency_graph.end())
    {
        const auto& edges = adjacency_entry->second;
        std::transform(edges.begin(), edges.end(), std::back_inserter(result),
                       [&node](const Edge& e) { return (e.start == node) ? e.end : e.start; });
    }
    return result;
}

std::vector<Point> MinimumSpanningTree::leaves() const
{
    std::vector<Point> result;
    for (std::pair<Point, std::vector<Edge>> node : adjacency_graph)
    {
        if (node.second.size() <= 1) //Leaves are nodes that have only one adjacent edge, or just the one node if the tree contains one node.
        {
            result.push_back(node.first);
        }
    }
    return result;
}

std::vector<Point> MinimumSpanningTree::vertices() const
{
    std::vector<Point> result;
    using MapValue = std::pair<Point, std::vector<Edge>>;
    std::transform(adjacency_graph.begin(), adjacency_graph.end(), std::back_inserter(result),
                   [](const MapValue& node) { return node.first; });
    return result;
}

}
