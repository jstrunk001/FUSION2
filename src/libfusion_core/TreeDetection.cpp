#include "fusion/trees/TreeDetection.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <list>
#include <memory>
#include <queue>
#include <unordered_map>
#include <unordered_set>

// HighPoints, Watershed (hierarchical queue), McGaughey ray-casting, and
// label-raster polygonization algorithms are adapted from Lazuli/Lapis
// (University of Washington).

namespace fusion::trees {

namespace {

constexpr double kPi = 3.14159265358979323846;
constexpr size_t kMaxWatershedBins = 1000000;

struct TreeTopLookup {
    double x{0.0};
    double y{0.0};
    double height{0.0};
};

std::unordered_map<int64_t, TreeTopLookup> BuildTopLookup(const std::vector<TreeTop>& tops) {
    std::unordered_map<int64_t, TreeTopLookup> lookup;
    lookup.reserve(tops.size());
    for (const auto& t : tops) {
        lookup[t.id] = {t.x, t.y, t.height};
    }
    return lookup;
}

class HierarchicalQueue {
public:
    HierarchicalQueue(double minVal, double maxVal, double requestedBinSize)
        : m_max(maxVal) {
        const double range = (std::max)(0.0, maxVal - minVal);
        double binSize = (requestedBinSize > 0.0 && std::isfinite(requestedBinSize)) ? requestedBinSize : 0.01;
        size_t nBins = 1;
        if (range > 0.0) {
            const double rawBins = std::ceil(range / binSize);
            if (!std::isfinite(rawBins) || rawBins > static_cast<double>(kMaxWatershedBins)) {
                binSize = range / static_cast<double>(kMaxWatershedBins);
                nBins = kMaxWatershedBins;
            } else {
                nBins = (std::max)(static_cast<size_t>(1), static_cast<size_t>(rawBins));
            }
        }
        m_binSize = binSize;
        m_queues.resize(nBins);
    }

    void Push(double height, size_t cell) {
        double rawBin = (m_max - height) / m_binSize;
        if (!(rawBin > 0.0)) rawBin = 0.0;
        size_t bin = (rawBin >= static_cast<double>(m_queues.size() - 1))
                         ? (m_queues.size() - 1)
                         : static_cast<size_t>(rawBin);
        if (bin < m_currentQueue) bin = m_currentQueue;
        m_queues[bin].push(cell);
        ++m_size;
    }

    size_t Pop() {
        while (m_currentQueue < m_queues.size() && m_queues[m_currentQueue].empty()) {
            ++m_currentQueue;
        }
        size_t cell = m_queues[m_currentQueue].front();
        m_queues[m_currentQueue].pop();
        --m_size;
        return cell;
    }

    bool Empty() const { return m_size == 0; }

private:
    double m_max{0.0};
    double m_binSize{0.01};
    size_t m_currentQueue{0};
    size_t m_size{0};
    std::vector<std::queue<size_t>> m_queues;
};

void SmoothMcGaugheyFusion(std::vector<double>& dists) {
    const size_t n = dists.size();
    if (n < 3) return;
    constexpr double kSpikeMultiplier = 0.25;

    std::vector<double> smoothed = dists;
    // Pass 1: outward spikes >= 25% longer than either neighbor.
    for (size_t i = 0; i < n; ++i) {
        const double cur = dists[i];
        const double prev = dists[(i + n - 1) % n];
        const double next = dists[(i + 1) % n];
        if ((cur - prev) >= cur * kSpikeMultiplier || (cur - next) >= cur * kSpikeMultiplier) {
            smoothed[i] = 0.5 * (prev + next);
        }
    }
    dists = smoothed;

    // Pass 2: inward spikes >= 25% shorter than either neighbor.
    for (size_t i = 0; i < n; ++i) {
        const double cur = dists[i];
        const double prev = dists[(i + n - 1) % n];
        const double next = dists[(i + 1) % n];
        if ((prev - cur) >= cur * kSpikeMultiplier || (next - cur) >= cur * kSpikeMultiplier) {
            smoothed[i] = 0.5 * (prev + next);
        }
    }
    dists = smoothed;

    // Pass 3: all remaining outward spikes strictly longer than both neighbors.
    for (size_t i = 0; i < n; ++i) {
        const double cur = dists[i];
        const double prev = dists[(i + n - 1) % n];
        const double next = dists[(i + 1) % n];
        if (prev < cur && next < cur) {
            smoothed[i] = 0.5 * (prev + next);
        }
    }
    dists = smoothed;
}

void SmoothMcGaugheySimple(std::vector<double>& dists) {
    const size_t n = dists.size();
    if (n < 3) return;
    std::vector<double> smoothed(n);
    for (size_t i = 0; i < n; ++i) {
        smoothed[i] = (dists[(i + n - 1) % n] + dists[i] + dists[(i + 1) % n]) / 3.0;
    }
    dists = std::move(smoothed);
}

std::optional<double> SampleCellCenter(const RasterGrid& grid, int row, int col) {
    if (row < 0 || row >= grid.rows || col < 0 || col >= grid.cols) return std::nullopt;
    if (!grid.IsValid(row, col)) return std::nullopt;
    return static_cast<double>(grid.Value(row, col));
}

std::optional<double> LinearInterp(double lowCoord, double highCoord, double targetCoord,
                                   const std::optional<double>& lowVal,
                                   const std::optional<double>& highVal) {
    if (lowVal && highVal) {
        const double span = highCoord - lowCoord;
        return ((highCoord - targetCoord) / span) * (*lowVal)
             + ((targetCoord - lowCoord) / span) * (*highVal);
    }
    if (lowVal) return *lowVal;
    if (highVal) return *highVal;
    return std::nullopt;
}

} // namespace

bool RasterGrid::IsValid(int row, int col) const {
    if (!data || row < 0 || row >= rows || col < 0 || col >= cols) return false;
    const float v = Value(row, col);
    return std::isfinite(v) && v != noData;
}

std::vector<TreeTop> DetectTreeTops(const RasterGrid& grid, const TreeIdOptions& options) {
    std::vector<TreeTop> result;
    if (!grid.data || grid.cols <= 0 || grid.rows <= 0 || !(grid.cellSize > 0.0)) {
        return result;
    }

    if (options.method == TreeIdMethod::Vlm) {
        int64_t nextId = 1;
        for (int r = 0; r < grid.rows; ++r) {
            for (int c = 0; c < grid.cols; ++c) {
                if (!grid.IsValid(r, c)) continue;
                const double h = static_cast<double>(grid.Value(r, c));
                if (h < options.minHeight) continue;

                const double winRadiusM = options.windowA + options.windowB * h;
                const int winRadiusCells = (std::max)(1, static_cast<int>(std::round(winRadiusM / grid.cellSize)));

                bool isMax = true;
                for (int dr = -winRadiusCells; dr <= winRadiusCells && isMax; ++dr) {
                    const int nr = r + dr;
                    if (nr < 0 || nr >= grid.rows) continue;
                    for (int dc = -winRadiusCells; dc <= winRadiusCells; ++dc) {
                        if (dr == 0 && dc == 0) continue;
                        const int nc = c + dc;
                        if (nc < 0 || nc >= grid.cols || !grid.IsValid(nr, nc)) continue;
                        if (static_cast<double>(grid.Value(nr, nc)) >= h) {
                            isMax = false;
                            break;
                        }
                    }
                }

                if (isMax) {
                    result.push_back({nextId++, r, c, grid.CellCenterX(c), grid.CellCenterY(r), h, winRadiusM * 2.0});
                }
            }
        }
        return result;
    }

    // HighPoints method (adapted from Lazuli HighPoints):
    // Priority split across the 8 neighbors ensures a flat plateau yields one top.
    constexpr int kHighRow[4] = {1, 0, 1, -1};
    constexpr int kHighCol[4] = {0, 1, 1, 1};
    constexpr int kLowRow[4] = {-1, 0, -1, 1};
    constexpr int kLowCol[4] = {0, -1, -1, -1};

    struct Candidate {
        int row{0};
        int col{0};
        float height{0.0f};
    };
    std::vector<Candidate> candidates;
    candidates.reserve(static_cast<size_t>(grid.cols) * grid.rows / 10 + 16);

    for (int r = 0; r < grid.rows; ++r) {
        for (int c = 0; c < grid.cols; ++c) {
            if (!grid.IsValid(r, c)) continue;
            const float center = grid.Value(r, c);
            if (static_cast<double>(center) < options.minHeight) continue;

            bool isHighPoint = true;
            for (int k = 0; k < 4; ++k) {
                const int nr = r + kHighRow[k];
                const int nc = c + kHighCol[k];
                if (!grid.IsValid(nr, nc)) continue;
                if (grid.Value(nr, nc) > center) {
                    isHighPoint = false;
                    break;
                }
            }
            if (isHighPoint) {
                for (int k = 0; k < 4; ++k) {
                    const int nr = r + kLowRow[k];
                    const int nc = c + kLowCol[k];
                    if (!grid.IsValid(nr, nc)) continue;
                    if (grid.Value(nr, nc) >= center) {
                        isHighPoint = false;
                        break;
                    }
                }
            }

            if (isHighPoint) {
                candidates.push_back({r, c, center});
            }
        }
    }

    if (options.minDist > 0.0) {
        std::stable_sort(candidates.begin(), candidates.end(),
                         [](const Candidate& a, const Candidate& b) { return a.height > b.height; });

        std::vector<uint8_t> masked(static_cast<size_t>(grid.cols) * grid.rows, 0);
        struct Offset {
            int dr;
            int dc;
        };
        const double distPix = options.minDist / grid.cellSize;
        const double distPixSq = distPix * distPix;
        const int maxPix = static_cast<int>(std::ceil(std::abs(distPix)));
        std::vector<Offset> circle;
        for (int dr = -maxPix; dr <= maxPix; ++dr) {
            for (int dc = -maxPix; dc <= maxPix; ++dc) {
                if (static_cast<double>(dr * dr + dc * dc) < distPixSq) {
                    circle.push_back({dr, dc});
                }
            }
        }

        int64_t nextId = 1;
        for (const auto& cand : candidates) {
            const size_t idx = static_cast<size_t>(cand.row) * grid.cols + cand.col;
            if (masked[idx]) continue;

            const double diam = (options.windowA + options.windowB * static_cast<double>(cand.height)) * 2.0;
            result.push_back({nextId++, cand.row, cand.col,
                              grid.CellCenterX(cand.col), grid.CellCenterY(cand.row),
                              static_cast<double>(cand.height), diam});

            for (const auto& off : circle) {
                const int nr = cand.row + off.dr;
                const int nc = cand.col + off.dc;
                if (nr >= 0 && nr < grid.rows && nc >= 0 && nc < grid.cols) {
                    masked[static_cast<size_t>(nr) * grid.cols + nc] = 1;
                }
            }
        }
        return result;
    }

    result.reserve(candidates.size());
    int64_t nextId = 1;
    for (const auto& cand : candidates) {
        const double diam = (options.windowA + options.windowB * static_cast<double>(cand.height)) * 2.0;
        result.push_back({nextId++, cand.row, cand.col,
                          grid.CellCenterX(cand.col), grid.CellCenterY(cand.row),
                          static_cast<double>(cand.height), diam});
    }
    return result;
}

std::optional<float> BilinearExtract(const RasterGrid& grid, double x, double y) {
    if (!grid.data || grid.cols <= 0 || grid.rows <= 0 || !(grid.cellSize > 0.0)) {
        return std::nullopt;
    }
    const double maxX = grid.minX + static_cast<double>(grid.cols) * grid.cellSize;
    const double minY = grid.maxY - static_cast<double>(grid.rows) * grid.cellSize;
    if (x < grid.minX || x > maxX || y < minY || y > grid.maxY) {
        return std::nullopt;
    }

    const int colLeft = static_cast<int>(std::floor((x - grid.minX - grid.cellSize * 0.5) / grid.cellSize));
    const int rowAbove = static_cast<int>(std::floor((grid.maxY - y - grid.cellSize * 0.5) / grid.cellSize));

    const double xLeft = grid.CellCenterX(colLeft);
    const double xRight = xLeft + grid.cellSize;
    const double yAbove = grid.CellCenterY(rowAbove);
    const double yBelow = yAbove - grid.cellSize;

    const auto ul = SampleCellCenter(grid, rowAbove, colLeft);
    const auto ur = SampleCellCenter(grid, rowAbove, colLeft + 1);
    const auto ll = SampleCellCenter(grid, rowAbove + 1, colLeft);
    const auto lr = SampleCellCenter(grid, rowAbove + 1, colLeft + 1);

    const auto below = LinearInterp(xLeft, xRight, x, ll, lr);
    const auto above = LinearInterp(xLeft, xRight, x, ul, ur);
    const auto val = LinearInterp(yBelow, yAbove, y, below, above);
    if (!val) return std::nullopt;
    return static_cast<float>(*val);
}

std::vector<int32_t> SegmentWatershed(const RasterGrid& grid,
                                      const std::vector<TreeTop>& tops,
                                      const WatershedOptions& options,
                                      std::vector<float>* crownHeightGrid) {
    const size_t totalCells = static_cast<size_t>((std::max)(0, grid.cols)) * static_cast<size_t>((std::max)(0, grid.rows));
    std::vector<int32_t> labels(totalCells, 0);
    if (crownHeightGrid) {
        crownHeightGrid->assign(totalCells, grid.noData);
    }
    if (!grid.data || totalCells == 0 || tops.empty()) {
        return labels;
    }

    // 1. Mark eligible canopy pixels and find maximum height for queue binning.
    constexpr int32_t kToBeLabeled = -1;
    bool hasEligible = false;
    double maxHt = options.minHeight;
    for (int r = 0; r < grid.rows; ++r) {
        for (int c = 0; c < grid.cols; ++c) {
            if (!grid.IsValid(r, c)) continue;
            const double h = static_cast<double>(grid.Value(r, c));
            if (h >= options.minHeight) {
                labels[static_cast<size_t>(r) * grid.cols + c] = kToBeLabeled;
                if (!hasEligible || h > maxHt) {
                    maxHt = h;
                    hasEligible = true;
                }
            }
        }
    }
    if (!hasEligible) {
        return labels;
    }

    // 2. Seed hierarchical queue with valid tree tops at or above minHeight.
    HierarchicalQueue queue(options.minHeight, maxHt, options.binSize);
    for (const auto& top : tops) {
        if (!grid.IsValid(top.row, top.col)) continue;
        const double h = static_cast<double>(grid.Value(top.row, top.col));
        if (h < options.minHeight) continue;
        const size_t idx = static_cast<size_t>(top.row) * grid.cols + top.col;
        labels[idx] = static_cast<int32_t>(top.id);
        queue.Push(h, idx);
    }

    // 3. Grow regions outward across 8-connected neighbors from highest to lowest.
    constexpr int kRowOff[8] = {1, -1, 0, 0, 1, -1, 1, -1};
    constexpr int kColOff[8] = {0, 0, 1, -1, 1, -1, -1, 1};
    while (!queue.Empty()) {
        const size_t idx = queue.Pop();
        const int row = static_cast<int>(idx / static_cast<size_t>(grid.cols));
        const int col = static_cast<int>(idx % static_cast<size_t>(grid.cols));
        const int32_t label = labels[idx];

        for (int k = 0; k < 8; ++k) {
            const int nr = row + kRowOff[k];
            const int nc = col + kColOff[k];
            if (nr < 0 || nc < 0 || nr >= grid.rows || nc >= grid.cols) continue;
            const size_t nIdx = static_cast<size_t>(nr) * grid.cols + nc;
            if (labels[nIdx] != kToBeLabeled) continue;
            labels[nIdx] = label;
            queue.Push(static_cast<double>((*grid.data)[nIdx]), nIdx);
        }
    }

    // 4. Clear any disconnected eligible cells that had no seed.
    for (int32_t& label : labels) {
        if (label == kToBeLabeled) label = 0;
    }

    // 5. Optional crown height raster assigning each pixel its seed tree's height.
    if (crownHeightGrid) {
        const auto lookup = BuildTopLookup(tops);
        for (size_t i = 0; i < totalCells; ++i) {
            const int32_t label = labels[i];
            if (label <= 0) continue;
            auto it = lookup.find(static_cast<int64_t>(label));
            if (it != lookup.end()) {
                (*crownHeightGrid)[i] = static_cast<float>(it->second.height);
            }
        }
    }

    return labels;
}

std::vector<CrownPolygon> VectorizeLabelRaster(const RasterGrid& grid,
                                               const std::vector<int32_t>& labels,
                                               const std::vector<TreeTop>& tops) {
    // Adapted from Lazuli/Lapis rasterToMultiPolygonForTaos.
    std::vector<CrownPolygon> crowns;
    const size_t totalCells = static_cast<size_t>((std::max)(0, grid.cols)) * static_cast<size_t>((std::max)(0, grid.rows));
    if (grid.cols <= 0 || grid.rows <= 0 || labels.size() != totalCells) {
        return crowns;
    }

    struct GridVertex {
        int row{0};
        int col{0};
    };
    enum class Handedness { Right, Left };
    struct Arc {
        std::list<GridVertex> vertices;
        std::weak_ptr<Arc> nextArc;
        Handedness handedness{Handedness::Left};
        Arc(GridVertex first, Handedness h) : handedness(h) { vertices.push_back(first); }
    };
    struct FullPolygonId {
        int32_t multiPolygonId{0};
        uint32_t polygonId{0};
        bool operator==(const FullPolygonId& other) const {
            return multiPolygonId == other.multiPolygonId && polygonId == other.polygonId;
        }
        bool operator!=(const FullPolygonId& other) const { return !(*this == other); }
    };
    struct TwoArms {
        bool horizontalIsSolid{false};
        bool verticalIsSolid{false};
        std::shared_ptr<Arc> horizontalArcOuter;
        std::shared_ptr<Arc> horizontalArcInner;
        std::shared_ptr<Arc> verticalArcOuter;
        std::shared_ptr<Arc> verticalArcInner;
        std::optional<FullPolygonId> thisPoly;
        std::optional<FullPolygonId> leftPoly;
        std::optional<FullPolygonId> abovePoly;
    };
    struct InProgressPolygon {
        std::shared_ptr<Arc> firstArc;
        std::unordered_set<std::shared_ptr<Arc>> allArcs;
    };

    // 1. 4-connected union-find to separate disconnected parts of the same ID.
    std::vector<uint32_t> parents(totalCells, 0);
    std::vector<uint32_t> pathBuf;
    auto findAncestor = [&](uint32_t start) -> uint32_t {
        pathBuf.clear();
        uint32_t current = start;
        uint32_t parent = parents[current];
        uint32_t grandparent = parents[parent];
        while (parent != grandparent) {
            pathBuf.push_back(current);
            current = parent;
            parent = grandparent;
            grandparent = parents[grandparent];
        }
        for (uint32_t id : pathBuf) {
            parents[id] = grandparent;
        }
        return grandparent;
    };

    bool anyPositive = false;
    for (int r = 0; r < grid.rows; ++r) {
        for (int c = 0; c < grid.cols; ++c) {
            const size_t idx = static_cast<size_t>(r) * grid.cols + c;
            const int32_t val = labels[idx];
            if (val <= 0) continue;
            anyPositive = true;

            const bool leftMatch = (c > 0 && labels[idx - 1] == val);
            const bool aboveMatch = (r > 0 && labels[idx - static_cast<size_t>(grid.cols)] == val);
            if (!leftMatch && !aboveMatch) {
                parents[idx] = static_cast<uint32_t>(idx);
            } else if (leftMatch && aboveMatch) {
                const uint32_t leftParent = findAncestor(static_cast<uint32_t>(idx - 1));
                const uint32_t aboveParent = findAncestor(static_cast<uint32_t>(idx - static_cast<size_t>(grid.cols)));
                parents[idx] = leftParent;
                parents[aboveParent] = leftParent;
            } else if (leftMatch) {
                parents[idx] = findAncestor(static_cast<uint32_t>(idx - 1));
            } else {
                parents[idx] = findAncestor(static_cast<uint32_t>(idx - static_cast<size_t>(grid.cols)));
            }
        }
    }
    if (!anyPositive) {
        return crowns;
    }

    // 2. Flatten union-find labels, count pixels, and record final row per ID.
    std::unordered_map<int32_t, int> finalRowById;
    std::unordered_map<int32_t, int> pixelCountById;
    for (int r = 0; r < grid.rows; ++r) {
        for (int c = 0; c < grid.cols; ++c) {
            const size_t idx = static_cast<size_t>(r) * grid.cols + c;
            const int32_t val = labels[idx];
            if (val <= 0) continue;
            parents[idx] = findAncestor(static_cast<uint32_t>(idx));
            finalRowById[val] = r;
            pixelCountById[val] += 1;
        }
    }
    std::vector<std::vector<int32_t>> idsByFinalRow(static_cast<size_t>(grid.rows));
    for (const auto& [id, lastRow] : finalRowById) {
        idsByFinalRow[static_cast<size_t>(lastRow)].push_back(id);
    }

    std::unordered_map<int32_t, std::unordered_map<uint32_t, InProgressPolygon>> allPolygons;
    auto addArcToPoly = [&](const std::shared_ptr<Arc>& arc, const FullPolygonId& id) {
        InProgressPolygon& poly = allPolygons[id.multiPolygonId][id.polygonId];
        if (!poly.firstArc) {
            poly.firstArc = arc;
        }
        poly.allArcs.insert(arc);
    };

    auto formRing = [&](std::shared_ptr<Arc> startArc, InProgressPolygon& inProgress) -> fusion::vector::VertexList {
        std::shared_ptr<Arc> currentArc = std::move(startArc);
        std::shared_ptr<Arc> stopArc = currentArc;
        std::list<GridVertex> ringGrid;
        do {
            if (!currentArc) break;
            if (currentArc->handedness != Handedness::Left) {
                currentArc->vertices.reverse();
            }
            if (!currentArc->vertices.empty()) {
                currentArc->vertices.pop_front();
            }
            inProgress.allArcs.erase(currentArc);
            ringGrid.splice(ringGrid.end(), currentArc->vertices);
            currentArc = currentArc->nextArc.lock();
        } while (currentArc && currentArc != stopArc);

        fusion::vector::VertexList ringXY;
        ringXY.reserve(ringGrid.size());
        for (const auto& gv : ringGrid) {
            ringXY.push_back({grid.minX + static_cast<double>(gv.col) * grid.cellSize,
                              grid.maxY - static_cast<double>(gv.row) * grid.cellSize});
        }
        return ringXY;
    };

    const auto topLookup = BuildTopLookup(tops);
    auto finalizeId = [&](int32_t id) {
        auto mapIt = allPolygons.find(id);
        if (mapIt == allPolygons.end()) return;

        CrownPolygon crown;
        crown.id = static_cast<int64_t>(id);
        crown.pixelCount = pixelCountById[id];
        for (auto& [partKey, inProgress] : mapIt->second) {
            (void)partKey;
            fusion::vector::Polygon poly;
            bool hasOuter = false;
            while (!inProgress.allArcs.empty()) {
                if (inProgress.firstArc) {
                    auto outerArc = inProgress.firstArc;
                    inProgress.firstArc.reset();
                    poly.outer = formRing(std::move(outerArc), inProgress);
                    hasOuter = true;
                } else {
                    auto holeArc = *inProgress.allArcs.begin();
                    poly.holes.push_back(formRing(std::move(holeArc), inProgress));
                }
            }
            if (hasOuter && poly.outer.size() >= 3) {
                crown.parts.push_back(std::move(poly));
            }
        }
        allPolygons.erase(mapIt);

        if (crown.parts.empty()) return;
        crown.area = MultiPolygonArea(crown.parts);
        crown.radius = std::sqrt(crown.area / kPi);
        if (auto it = topLookup.find(crown.id); it != topLookup.end()) {
            crown.x = it->second.x;
            crown.y = it->second.y;
            crown.height = it->second.height;
        }
        crowns.push_back(std::move(crown));
    };

    // 3. Topological edge trace across (rows + 1) x (cols + 1) grid corners.
    const int nCornerCols = grid.cols + 1;
    std::vector<TwoArms> prevRow(static_cast<size_t>(nCornerCols));
    for (int row = 0; row <= grid.rows; ++row) {
        std::vector<TwoArms> thisRow(static_cast<size_t>(nCornerCols));

        for (int col = 0; col <= grid.cols; ++col) {
            TwoArms& cur = thisRow[static_cast<size_t>(col)];
            if (row < grid.rows && col < grid.cols) {
                const size_t idx = static_cast<size_t>(row) * grid.cols + col;
                if (labels[idx] > 0) {
                    cur.thisPoly = FullPolygonId{labels[idx], parents[idx]};
                }
            }

            bool leftHorizSolid = false;
            bool aboveVertSolid = false;
            TwoArms* left = nullptr;
            TwoArms* above = nullptr;

            if (col == 0) {
                cur.verticalIsSolid = true;
            } else {
                left = &thisRow[static_cast<size_t>(col - 1)];
                cur.leftPoly = left->thisPoly;
                leftHorizSolid = left->horizontalIsSolid;
                cur.verticalIsSolid = (col == grid.cols) ? true : (cur.leftPoly != cur.thisPoly);
            }

            if (row == 0) {
                cur.horizontalIsSolid = true;
            } else {
                above = &prevRow[static_cast<size_t>(col)];
                cur.abovePoly = above->thisPoly;
                aboveVertSolid = above->verticalIsSolid;
                cur.horizontalIsSolid = (row == grid.rows) ? true : (cur.abovePoly != cur.thisPoly);
            }

            constexpr uint8_t kThisVert = 1u << 0;
            constexpr uint8_t kThisHoriz = 1u << 1;
            constexpr uint8_t kUpperVert = 1u << 2;
            constexpr uint8_t kLeftHoriz = 1u << 3;
            const uint8_t caseMask = (cur.verticalIsSolid ? kThisVert : 0u)
                                   | (cur.horizontalIsSolid ? kThisHoriz : 0u)
                                   | (aboveVertSolid ? kUpperVert : 0u)
                                   | (leftHorizSolid ? kLeftHoriz : 0u);

            const GridVertex vertex{row, col};
            auto connectLeftFirst = [](const std::shared_ptr<Arc>& a, const std::shared_ptr<Arc>& b) {
                if (!a || !b) return;
                auto leftArc = (a->handedness == Handedness::Left) ? a : b;
                auto rightArc = (a->handedness == Handedness::Right) ? a : b;
                leftArc->nextArc = rightArc;
            };
            auto connectRightFirst = [](const std::shared_ptr<Arc>& a, const std::shared_ptr<Arc>& b) {
                if (!a || !b) return;
                auto leftArc = (a->handedness == Handedness::Left) ? a : b;
                auto rightArc = (a->handedness == Handedness::Right) ? a : b;
                rightArc->nextArc = leftArc;
            };
            auto closeUpperLeftPolyInner = [&]() {
                if (!above || !left) return;
                above->verticalArcOuter->vertices.push_back(vertex);
                left->horizontalArcOuter->vertices.push_back(vertex);
                connectLeftFirst(above->verticalArcOuter, left->horizontalArcOuter);
            };
            auto upperVertContinueCornerInner = [&]() {
                if (!above) return;
                above->verticalArcInner->vertices.push_back(vertex);
                cur.horizontalArcOuter = above->verticalArcInner;
            };
            auto leftHorizContinueCornerInner = [&]() {
                if (!left) return;
                left->horizontalArcInner->vertices.push_back(vertex);
                cur.verticalArcOuter = left->horizontalArcInner;
            };
            auto makeNewArcsForInnerPoly = [&]() {
                cur.verticalArcInner = std::make_shared<Arc>(vertex, Handedness::Right);
                cur.horizontalArcInner = std::make_shared<Arc>(vertex, Handedness::Left);
                connectRightFirst(cur.verticalArcInner, cur.horizontalArcInner);
                if (cur.thisPoly) {
                    addArcToPoly(cur.verticalArcInner, *cur.thisPoly);
                    addArcToPoly(cur.horizontalArcInner, *cur.thisPoly);
                }
            };
            auto continueOuterHoriz = [&]() {
                if (left) cur.horizontalArcOuter = left->horizontalArcOuter;
            };
            auto continueOuterVert = [&]() {
                if (above) cur.verticalArcOuter = above->verticalArcOuter;
            };
            auto makeNewArcsForOuterPoly = [&]() {
                cur.verticalArcOuter = std::make_shared<Arc>(vertex, Handedness::Left);
                cur.horizontalArcOuter = std::make_shared<Arc>(vertex, Handedness::Right);
                connectRightFirst(cur.verticalArcOuter, cur.horizontalArcOuter);
                if (cur.leftPoly) addArcToPoly(cur.verticalArcOuter, *cur.leftPoly);
                if (cur.abovePoly) addArcToPoly(cur.horizontalArcOuter, *cur.abovePoly);
            };
            auto continueInnerVert = [&]() {
                if (above) cur.verticalArcInner = above->verticalArcInner;
            };
            auto leftHorizContinueCornerOuter = [&]() {
                if (!left) return;
                left->horizontalArcOuter->vertices.push_back(vertex);
                cur.verticalArcInner = left->horizontalArcOuter;
            };
            auto continueInnerHoriz = [&]() {
                if (left) cur.horizontalArcInner = left->horizontalArcInner;
            };
            auto upperVertContinueCornerOuter = [&]() {
                if (!above) return;
                above->verticalArcOuter->vertices.push_back(vertex);
                cur.horizontalArcInner = above->verticalArcOuter;
            };
            auto closeUpperLeftPolyOuter = [&]() {
                if (!above || !left) return;
                above->verticalArcInner->vertices.push_back(vertex);
                left->horizontalArcInner->vertices.push_back(vertex);
                connectLeftFirst(above->verticalArcInner, left->horizontalArcInner);
            };

            switch (caseMask) {
                case (kThisVert | kThisHoriz | kUpperVert | kLeftHoriz):
                    closeUpperLeftPolyInner();
                    upperVertContinueCornerInner();
                    leftHorizContinueCornerInner();
                    makeNewArcsForInnerPoly();
                    break;
                case (kThisVert | kThisHoriz | kLeftHoriz):
                    continueOuterHoriz();
                    leftHorizContinueCornerInner();
                    makeNewArcsForInnerPoly();
                    break;
                case (kThisVert | kThisHoriz | kUpperVert):
                    continueOuterVert();
                    upperVertContinueCornerInner();
                    makeNewArcsForInnerPoly();
                    break;
                case (kThisVert | kThisHoriz):
                    makeNewArcsForInnerPoly();
                    makeNewArcsForOuterPoly();
                    break;
                case (kThisVert | kUpperVert | kLeftHoriz):
                    closeUpperLeftPolyInner();
                    leftHorizContinueCornerInner();
                    continueInnerVert();
                    break;
                case (kThisVert | kLeftHoriz):
                    leftHorizContinueCornerInner();
                    leftHorizContinueCornerOuter();
                    break;
                case (kThisVert | kUpperVert):
                    continueOuterVert();
                    continueInnerVert();
                    break;
                case (kThisHoriz | kUpperVert | kLeftHoriz):
                    closeUpperLeftPolyInner();
                    continueInnerHoriz();
                    upperVertContinueCornerInner();
                    break;
                case (kThisHoriz | kLeftHoriz):
                    continueInnerHoriz();
                    continueOuterHoriz();
                    break;
                case (kThisHoriz | kUpperVert):
                    upperVertContinueCornerInner();
                    upperVertContinueCornerOuter();
                    break;
                case (kUpperVert | kLeftHoriz):
                    closeUpperLeftPolyInner();
                    closeUpperLeftPolyOuter();
                    break;
                case 0:
                default:
                    // Cases 0 (interior) and impossible single-arm masks are skipped safely.
                    break;
            }
        }

        prevRow = std::move(thisRow);
        if (row > 0) {
            for (int32_t id : idsByFinalRow[static_cast<size_t>(row - 1)]) {
                finalizeId(id);
            }
        }
    }

    std::sort(crowns.begin(), crowns.end(),
              [](const CrownPolygon& a, const CrownPolygon& b) { return a.id < b.id; });
    return crowns;
}

std::vector<CrownPolygon> SegmentMcGaughey(const RasterGrid& grid,
                                           const std::vector<TreeTop>& tops,
                                           const McGaugheyOptions& options) {
    // Adapted from Lazuli/Lapis McGaugheySegment, fixing two bugs:
    //  1) keeping optional<float> on nextHeight so hitting nodata terminates cleanly,
    //  2) using (i + n - 1) % n so non-power-of-two vertex counts never underflow.
    std::vector<CrownPolygon> crowns;
    if (!grid.data || grid.cols <= 0 || grid.rows <= 0 || !(grid.cellSize > 0.0) || options.numVertices < 3) {
        return crowns;
    }

    const int nVertices = options.numVertices;
    const double angleSpacing = (2.0 * kPi) / static_cast<double>(nVertices);
    const double sqrtTwo = std::sqrt(2.0);
    constexpr int kMaxPoints = 1023;

    crowns.reserve(tops.size());
    std::vector<double> vertexDistances;
    vertexDistances.reserve(static_cast<size_t>(nVertices));

    for (const auto& top : tops) {
        if (!grid.IsValid(top.row, top.col)) continue;
        const double height = static_cast<double>(grid.Value(top.row, top.col));
        if (!(height > 0.0)) continue;

        const double heightCutoff = height * options.heightCutoffFactor;
        const double maxDist = height * options.maxDistFactor;
        const int nPoints = (std::max)(1, (std::min)(kMaxPoints, static_cast<int>(maxDist * sqrtTwo / grid.cellSize)));
        const double pointSpacing = maxDist / static_cast<double>(nPoints);

        vertexDistances.clear();
        for (int vIdx = 0; vIdx < nVertices; ++vIdx) {
            const double angle = angleSpacing * static_cast<double>(vIdx);
            const double cosA = std::cos(angle);
            const double sinA = std::sin(angle);

            auto sampleAtStep = [&](int step) -> std::optional<float> {
                const double sx = top.x + static_cast<double>(step) * cosA * pointSpacing;
                const double sy = top.y + static_cast<double>(step) * sinA * pointSpacing;
                return BilinearExtract(grid, sx, sy);
            };

            int currentStep = 1;
            double prevHeight = height;
            std::optional<float> currentHeight = sampleAtStep(currentStep);
            std::optional<float> nextHeight = sampleAtStep(currentStep + 1);

            bool boundaryFound = !currentHeight.has_value();
            while (!boundaryFound) {
                if (currentStep >= nPoints) {
                    boundaryFound = true;
                } else if (!nextHeight.has_value()) {
                    boundaryFound = true;
                } else {
                    const double curH = static_cast<double>(*currentHeight);
                    const double nxtH = static_cast<double>(*nextHeight);
                    if (curH < prevHeight && curH <= nxtH) {
                        boundaryFound = true;
                    } else if (curH < heightCutoff && prevHeight < heightCutoff && nxtH < heightCutoff) {
                        boundaryFound = true;
                    } else {
                        const double prevDiff = prevHeight - curH;
                        const double nextDiff = curH - nxtH;
                        if (prevDiff > 0.0 && nextDiff > 0.0 && nextDiff > prevDiff * options.slopeChangeFactor) {
                            boundaryFound = true;
                        }
                    }
                }

                if (!boundaryFound) {
                    ++currentStep;
                    prevHeight = static_cast<double>(*currentHeight);
                    currentHeight = nextHeight;
                    nextHeight = sampleAtStep(currentStep + 1);
                }
            }

            vertexDistances.push_back(static_cast<double>(currentStep) * pointSpacing);
        }

        if (options.smooth == McGaugheySmooth::Fusion) {
            SmoothMcGaugheyFusion(vertexDistances);
        } else if (options.smooth == McGaugheySmooth::Simple) {
            SmoothMcGaugheySimple(vertexDistances);
        }

        fusion::vector::VertexList ring;
        ring.reserve(static_cast<size_t>(nVertices));
        for (int vIdx = 0; vIdx < nVertices; ++vIdx) {
            const double angle = angleSpacing * static_cast<double>(vIdx);
            ring.push_back({top.x + vertexDistances[static_cast<size_t>(vIdx)] * std::cos(angle),
                            top.y + vertexDistances[static_cast<size_t>(vIdx)] * std::sin(angle)});
        }
        // Clockwise outer ring, matching Lazuli's McGaugheySegment.
        std::reverse(ring.begin(), ring.end());

        CrownPolygon crown;
        crown.id = top.id;
        crown.x = top.x;
        crown.y = top.y;
        crown.height = height;
        fusion::vector::Polygon poly;
        poly.outer = std::move(ring);
        crown.parts.push_back(std::move(poly));
        crown.area = MultiPolygonArea(crown.parts);
        crown.radius = std::sqrt(crown.area / kPi);
        crown.pixelCount = 0;
        crowns.push_back(std::move(crown));
    }

    return crowns;
}

double RingArea(const fusion::vector::VertexList& ring) {
    if (ring.size() < 3) return 0.0;
    // Shift relative to the first vertex so large projected coordinates (UTM,
    // State Plane) do not lose precision to catastrophic cancellation.
    const double originX = ring[0].x;
    const double originY = ring[0].y;
    double sum = 0.0;
    const size_t n = ring.size();
    for (size_t i = 0; i < n; ++i) {
        const auto& a = ring[i];
        const auto& b = ring[(i + 1) % n];
        sum += (a.x - originX) * (b.y - originY) - (b.x - originX) * (a.y - originY);
    }
    return 0.5 * std::abs(sum);
}

double MultiPolygonArea(const std::vector<fusion::vector::Polygon>& parts) {
    double total = 0.0;
    for (const auto& poly : parts) {
        double partArea = RingArea(poly.outer);
        for (const auto& hole : poly.holes) {
            partArea -= RingArea(hole);
        }
        if (partArea > 0.0) {
            total += partArea;
        }
    }
    return total;
}

bool WriteTreeTopsGeoPackage(const std::filesystem::path& outputPath,
                             const std::vector<TreeTop>& tops,
                             const std::string& projectionWKT,
                             std::string& error) {
    fusion::vector::GeoPackageWriter writer;
    if (!writer.Open(outputPath, error)) {
        return false;
    }
    const std::vector<fusion::vector::FieldDef> fields = {
        {"ID", fusion::vector::FieldType::Integer64},
        {"X", fusion::vector::FieldType::Real},
        {"Y", fusion::vector::FieldType::Real},
        {"Height", fusion::vector::FieldType::Real},
        {"CrownDiameter", fusion::vector::FieldType::Real},
    };
    const int layer = writer.AddLayer("tree_tops", fusion::vector::GeometryType::Point, fields, projectionWKT, error);
    if (layer < 0) {
        return false;
    }
    for (const auto& top : tops) {
        if (!writer.AddPoint(layer, top.x, top.y, {top.id, top.x, top.y, top.height, top.crownDiameter})) {
            std::string closeErr;
            writer.Close(closeErr);
            error = closeErr.empty() ? "failed to write tree top point to GeoPackage" : closeErr;
            return false;
        }
    }
    return writer.Close(error);
}

bool WriteCrownsGeoPackage(const std::filesystem::path& outputPath,
                           const std::vector<CrownPolygon>& crowns,
                           const std::string& projectionWKT,
                           std::string& error) {
    fusion::vector::GeoPackageWriter writer;
    if (!writer.Open(outputPath, error)) {
        return false;
    }
    const std::vector<fusion::vector::FieldDef> fields = {
        {"ID", fusion::vector::FieldType::Integer64},
        {"X", fusion::vector::FieldType::Real},
        {"Y", fusion::vector::FieldType::Real},
        {"Height", fusion::vector::FieldType::Real},
        {"Area", fusion::vector::FieldType::Real},
        {"Radius", fusion::vector::FieldType::Real},
    };
    const int crownsLayer = writer.AddLayer("crowns", fusion::vector::GeometryType::MultiPolygon, fields, projectionWKT, error);
    if (crownsLayer < 0) {
        return false;
    }
    const int topsLayer = writer.AddLayer("tree_tops", fusion::vector::GeometryType::Point, fields, projectionWKT, error);
    if (topsLayer < 0) {
        return false;
    }
    for (const auto& crown : crowns) {
        const std::vector<fusion::vector::FieldValue> vals = {
            crown.id, crown.x, crown.y, crown.height, crown.area, crown.radius
        };
        if (!writer.AddMultiPolygon(crownsLayer, crown.parts, vals)
            || !writer.AddPoint(topsLayer, crown.x, crown.y, vals)) {
            std::string closeErr;
            writer.Close(closeErr);
            error = closeErr.empty() ? "failed to write crown feature to GeoPackage" : closeErr;
            return false;
        }
    }
    return writer.Close(error);
}

} // namespace fusion::trees
