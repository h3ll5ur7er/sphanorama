#include "utilities/rotation_averaging.h"

#include <algorithm>
#include <cmath>
#include <optional>
#include <limits>
#include <numbers>
#include <utility>

#include "utilities/quaternion.h"
#include "utilities/quaternion_average.h"

namespace sphanorama {
namespace {

constexpr double kDegPerRad = 180.0 / std::numbers::pi;

// The largest move of a frame, in degrees, below which a sweep counts as having changed nothing.
//
// Far under what a build can show. What a sweep leaves is a small part of what it found, so the answer is
// nearer to where it comes to rest than this. Two decades tighter, rounding alone keeps a frame on light
// edges moving.
constexpr double kSettledDeg = 1e-5;

// How many sweeps the solver is allowed before it reports that it did not settle.
//
// Edges that agree settle in two to four, over a closed ring of 2 to 200 frames, with anchors three
// degrees out that weigh from 1e-9 to 10 beside an edge's 1. What takes more is edges that contradict
// each other. Over a thousand graphs of 32 frames on edges that weigh from a thousandth to one, by how
// far out an edge can be:
//
//     degrees out     mean    most
//              15        5       6
//              60       11      25
//             any       99    1000, by one of them
//
// So this is out of reach of a capture, and stops what is no capture at all.
constexpr int kMaxSweeps = 1000;

// The separation under which an average is a tie, for a frame's own and for a piece's gauge alike.
//
// Wider than `AverageQuaternions`' own threshold, because a neighbour updated earlier in the same sweep
// tilts a frame's predictions, and evidence that cancels reaches the average a millionth apart. Of two
// predictions that weigh the same, this is 0.057 degrees short of a half turn (ADR 0080).
constexpr double kTieSeparation = 1e-3;

constexpr size_t At(int32_t i) { return static_cast<size_t>(i); }

// One end of one edge, from the point of view of a frame it touches.
struct Incidence {
  int32_t edge = 0;
  bool asTo = false;   // true when this frame is the edge's `to`
};

// The input once it is checked. Every rotation in it is a unit one.
struct Graph {
  int32_t frames = 0;
  std::span<const RelativeRotation> edges;
  std::vector<Quat> measured;             // each edge's rotation
  std::vector<char> believed;             // whether each edge weighs anything
  std::vector<std::optional<Quat>> anchors;
  double anchorWeight = 0.0;
  std::vector<std::vector<Incidence>> incident;  // the believed edges at each frame

  int32_t Beyond(const Incidence& touch) const {
    const RelativeRotation& edge = edges[At(touch.edge)];
    return touch.asTo ? edge.from : edge.to;
  }
};

// The answer as the sweeps change it. An unplaced frame holds the identity and is never averaged.
struct Estimate {
  std::vector<Quat> rotations;
  std::vector<char> placed;
  std::vector<char> tied;
};

// Where an edge puts the frame at one end of it, given the frame at the other.
Quat Across(const Quat& known, bool knownIsTo, const Quat& measured) {
  return Normalize(Multiply(known, knownIsTo ? measured : Conjugate(measured)));
}

// `q` as a unit rotation, or none where it is not a rotation. Divided by the norm the gate tested: a
// second evaluation can round to the other side of the gate, and then the identity stands in for a
// measurement.
std::optional<Quat> AsUnit(const Quat& q) {
  const std::optional<double> norm = UsableNorm(q);
  if (!norm) return std::nullopt;
  return Quat{q.w / *norm, q.x / *norm, q.y / *norm, q.z / *norm};
}

// The input as a graph, or none where any of it cannot be read. All of it is checked before any is
// used, and an index is checked whatever its edge weighs.
std::optional<Graph> ReadGraph(std::span<const RelativeRotation> edges,
                               std::span<const Quat> anchors, double anchorWeight) {
  if (!std::isfinite(anchorWeight) || anchorWeight < 0.0) return std::nullopt;
  // Refused here because the cast below would wrap, and answer for the few frames it wrapped to.
  constexpr size_t kMostIndexable = static_cast<size_t>(std::numeric_limits<int32_t>::max());
  if (anchors.size() > kMostIndexable || edges.size() > kMostIndexable) return std::nullopt;

  Graph graph;
  graph.frames = static_cast<int32_t>(anchors.size());
  graph.edges = edges;
  graph.anchorWeight = anchorWeight;
  graph.measured.reserve(edges.size());
  for (const RelativeRotation& edge : edges) {
    if (edge.from < 0 || edge.from >= graph.frames || edge.to < 0 || edge.to >= graph.frames) {
      return std::nullopt;
    }
    if (edge.from == edge.to) return std::nullopt;
    const std::optional<Quat> unit = AsUnit(edge.rotation);
    if (!unit) return std::nullopt;
    if (!std::isfinite(edge.weight) || edge.weight < 0.0) return std::nullopt;
    graph.measured.push_back(*unit);
  }

  graph.anchors.reserve(anchors.size());
  for (const Quat& anchor : anchors) graph.anchors.push_back(AsUnit(anchor));

  graph.incident.resize(anchors.size());
  graph.believed.assign(edges.size(), 0);
  for (size_t k = 0; k < edges.size(); ++k) {
    if (!(edges[k].weight > 0.0)) continue;
    graph.believed[k] = 1;
    graph.incident[At(edges[k].from)].push_back(Incidence{static_cast<int32_t>(k), false});
    graph.incident[At(edges[k].to)].push_back(Incidence{static_cast<int32_t>(k), true});
  }
  return graph;
}

// Somewhere for every frame to be improved from, since a sweep cannot average a frame whose neighbours
// are nowhere. An anchored frame starts at its anchor, and the rest are walked outward along the edges.
Estimate PlaceFromAnchors(const Graph& graph) {
  Estimate at{std::vector<Quat>(At(graph.frames)), std::vector<char>(At(graph.frames), 0),
              std::vector<char>(At(graph.frames), 0)};
  std::vector<int32_t> reached;
  reached.reserve(At(graph.frames));
  for (int32_t i = 0; i < graph.frames; ++i) {
    if (!graph.anchors[At(i)]) continue;
    at.rotations[At(i)] = *graph.anchors[At(i)];
    at.placed[At(i)] = 1;
    reached.push_back(i);
  }
  for (size_t head = 0; head < reached.size(); ++head) {
    const int32_t here = reached[head];
    for (const Incidence& touch : graph.incident[At(here)]) {
      const int32_t other = graph.Beyond(touch);
      if (at.placed[At(other)] != 0) continue;
      at.rotations[At(other)] =
          Across(at.rotations[At(here)], touch.asTo, graph.measured[At(touch.edge)]);
      at.placed[At(other)] = 1;
      reached.push_back(other);
    }
  }
  return at;
}

// The placed frames in groups that believed edges join. Each holds an anchor, since placing starts from
// one, and each has a gauge of its own: no anchor in one says where another sits.
std::vector<std::vector<int32_t>> Pieces(const Graph& graph, const Estimate& at) {
  std::vector<std::vector<int32_t>> pieces;
  std::vector<char> grouped(At(graph.frames), 0);
  for (int32_t seed = 0; seed < graph.frames; ++seed) {
    if (at.placed[At(seed)] == 0 || grouped[At(seed)] != 0) continue;
    std::vector<int32_t> piece{seed};
    grouped[At(seed)] = 1;
    for (size_t head = 0; head < piece.size(); ++head) {
      for (const Incidence& touch : graph.incident[At(piece[head])]) {
        const int32_t other = graph.Beyond(touch);
        if (grouped[At(other)] != 0) continue;
        grouped[At(other)] = 1;
        piece.push_back(other);
      }
    }
    pieces.push_back(std::move(piece));
  }
  return pieces;
}

/**
 * Which neighbours of each frame only that frame places, parallel to `Graph::incident`.
 *
 * Take the frame away, and whatever such a neighbour is still joined to holds no anchor. So what it says
 * of the frame is the frame's own place handed back. Averaged in, it would outvote evidence that
 * cancels, and settle a tie by where the walk first put the frame.
 */
std::vector<std::vector<char>> Echoes(const Graph& graph, const Estimate& at) {
  std::vector<std::vector<char>> echo(At(graph.frames));
  // The parts left when a frame is taken away. Labels are unique across frames, so `part` is never
  // cleared: a label is one of this frame's parts exactly when it is at least `first`.
  std::vector<int32_t> part(At(graph.frames), -1);
  std::vector<char> partAnchored;
  std::vector<int32_t> queue;
  int32_t next = 0;
  for (int32_t i = 0; i < graph.frames; ++i) {
    const std::vector<Incidence>& touches = graph.incident[At(i)];
    echo[At(i)].assign(touches.size(), 0);
    if (at.placed[At(i)] == 0) continue;
    const int32_t first = next;
    partAnchored.clear();
    for (size_t t = 0; t < touches.size(); ++t) {
      const int32_t neighbour = graph.Beyond(touches[t]);
      // Its part holds an anchor, itself. So where every frame has one, as in a build, nothing is walked.
      if (graph.anchors[At(neighbour)]) continue;
      if (part[At(neighbour)] < first) {
        const int32_t label = next++;
        partAnchored.push_back(0);
        queue.assign(1, neighbour);
        part[At(neighbour)] = label;
        for (size_t head = 0; head < queue.size(); ++head) {
          if (graph.anchors[At(queue[head])]) partAnchored[At(label - first)] = 1;
          for (const Incidence& onward : graph.incident[At(queue[head])]) {
            const int32_t beyond = graph.Beyond(onward);
            if (beyond == i || part[At(beyond)] >= first) continue;
            part[At(beyond)] = label;
            queue.push_back(beyond);
          }
        }
      }
      echo[At(i)][t] = partAnchored[At(part[At(neighbour)] - first)] == 0;
    }
  }
  return echo;
}

// Moves each frame to the weighted average of where its anchor and its edges say it is. A frame moved
// is read by its neighbours in the same sweep, so what one learns crosses the graph in one.
//
// The largest move in degrees, or none if an average was refused. Nothing that reaches an average is
// refused today; were it, the frame would hold an identity nobody measured.
std::optional<double> AverageFrames(const Graph& graph, const std::vector<std::vector<char>>& echo,
                                    Estimate* at) {
  double largestMoveDeg = 0.0;
  std::vector<Quat> predictions;
  std::vector<double> weights;
  for (int32_t i = 0; i < graph.frames; ++i) {
    if (at->placed[At(i)] == 0) continue;
    predictions.clear();
    weights.clear();
    if (graph.anchors[At(i)] && graph.anchorWeight > 0.0) {
      predictions.push_back(*graph.anchors[At(i)]);
      weights.push_back(graph.anchorWeight);
    }
    const std::vector<Incidence>& touches = graph.incident[At(i)];
    for (size_t t = 0; t < touches.size(); ++t) {
      if (echo[At(i)][t] != 0) continue;
      predictions.push_back(Across(at->rotations[At(graph.Beyond(touches[t]))], !touches[t].asTo,
                                   graph.measured[At(touches[t].edge)]));
      weights.push_back(graph.edges[At(touches[t].edge)].weight);
    }
    if (predictions.empty()) continue;

    const QuaternionAverage average = AverageQuaternions(predictions, weights);
    if (!average.valid) return std::nullopt;
    if (average.separation < kTieSeparation) at->tied[At(i)] = 1;
    largestMoveDeg = std::max(
        largestMoveDeg, AngleBetween(at->rotations[At(i)], average.rotation) * kDegPerRad);
    at->rotations[At(i)] = average.rotation;
  }
  return largestMoveDeg;
}

// Turns each piece bodily to where its anchors agree best, which no edge can see. Left to the averages
// of its frames, a lightly weighed gauge crawls, too little a sweep for the stopping rule to notice
// (ADR 0064). The largest turn in degrees, or none if an average was refused, as above.
std::optional<double> TurnPiecesToAnchors(const Graph& graph,
                                          const std::vector<std::vector<int32_t>>& pieces,
                                          Estimate* at) {
  double largestMoveDeg = 0.0;
  std::vector<Quat> offsets;
  for (const std::vector<int32_t>& piece : pieces) {
    offsets.clear();
    for (const int32_t i : piece) {
      if (!graph.anchors[At(i)]) continue;
      offsets.push_back(Normalize(Multiply(*graph.anchors[At(i)], Conjugate(at->rotations[At(i)]))));
    }
    const QuaternionAverage gauge = AverageQuaternions(offsets, {});
    if (!gauge.valid) return std::nullopt;
    // Anchors a half turn apart about where the piece sits. One frame stands for all of them, since a
    // tie names its whole piece.
    if (gauge.separation < kTieSeparation) at->tied[At(piece.front())] = 1;
    largestMoveDeg = std::max(largestMoveDeg, AngleBetween(Quat{}, gauge.rotation) * kDegPerRad);
    for (const int32_t i : piece) {
      at->rotations[At(i)] = Normalize(Multiply(gauge.rotation, at->rotations[At(i)]));
    }
  }
  return largestMoveDeg;
}

// The weights as the equations that turning every frame at once has to satisfy, factored: Cholesky's
// lower triangle, row by row. No sweep changes a weight, so once a solve is enough. Empty where the
// weights are too far apart for a double to add them up.
std::vector<double> FactorWeights(const Graph& graph, const Estimate& at,
                                  const std::vector<std::vector<int32_t>>& pieces) {
  const size_t n = At(graph.frames);
  std::vector<double> lower(n * n, 0.0);
  const auto entry = [&](size_t row, size_t column) -> double& { return lower[row * n + column]; };
  for (size_t k = 0; k < graph.edges.size(); ++k) {
    const size_t from = At(graph.edges[k].from);
    const size_t to = At(graph.edges[k].to);
    if (graph.believed[k] == 0 || at.placed[from] == 0) continue;
    entry(from, from) += graph.edges[k].weight;
    entry(to, to) += graph.edges[k].weight;
    entry(std::max(from, to), std::min(from, to)) -= graph.edges[k].weight;
  }
  for (size_t i = 0; i < n; ++i) {
    if (graph.anchors[i]) entry(i, i) += graph.anchorWeight;
    if (at.placed[i] == 0) entry(i, i) = 1.0;
  }
  // Where no anchor holds a piece one of its frames is held, or the piece could turn as a whole.
  if (!(graph.anchorWeight > 0.0)) {
    for (const std::vector<int32_t>& piece : pieces) entry(At(piece.front()), At(piece.front())) += 1.0;
  }
  for (size_t row = 0; row < n; ++row) {
    for (size_t column = 0; column <= row; ++column) {
      double left = entry(row, column);
      for (size_t k = 0; k < column; ++k) left -= entry(row, k) * entry(column, k);
      if (row == column && !(left > 0.0)) return {};
      entry(row, column) = row == column ? std::sqrt(left) : left / entry(column, column);
    }
  }
  return lower;
}

std::vector<double> SolveFactored(const std::vector<double>& lower, std::vector<double> v) {
  const size_t n = v.size();
  for (size_t row = 0; row < n; ++row) {
    for (size_t k = 0; k < row; ++k) v[row] -= lower[row * n + k] * v[k];
    v[row] /= lower[row * n + row];
  }
  for (size_t row = n; row-- > 0;) {
    for (size_t k = row + 1; k < n; ++k) v[row] -= lower[k * n + row] * v[k];
    v[row] /= lower[row * n + row];
  }
  return v;
}

// Turns all the frames at once to where the edges and anchors pulling on them balance, taking the pulls
// to change in proportion to the turns. The largest turn, in degrees.
//
// The averages move a frame only as far as its neighbours let it. So two parts that light edges join
// swing toward each other by less a sweep than the stopping rule notices, and a long ring bends as
// slowly. Nothing is slow here. A pull is the sine of its angle, as it is in the averages, so both come
// to rest in the same place.
double TurnTogether(const Graph& graph, const std::vector<double>& lower, Estimate* at) {
  if (lower.empty()) return 0.0;
  const size_t n = At(graph.frames);
  std::vector<double> x(n, 0.0), y(n, 0.0), z(n, 0.0);
  const auto pull = [&](size_t i, double weight, const Quat& turn) {
    const double scale = 2.0 * weight * turn.w;
    x[i] += scale * turn.x;
    y[i] += scale * turn.y;
    z[i] += scale * turn.z;
  };
  for (size_t k = 0; k < graph.edges.size(); ++k) {
    const size_t from = At(graph.edges[k].from);
    const size_t to = At(graph.edges[k].to);
    if (graph.believed[k] == 0 || at->placed[from] == 0) continue;
    const Quat turn = Multiply(Multiply(at->rotations[to], graph.measured[k]),
                               Conjugate(at->rotations[from]));
    pull(from, graph.edges[k].weight, turn);
    pull(to, graph.edges[k].weight, Conjugate(turn));
  }
  for (size_t i = 0; i < n; ++i) {
    if (!graph.anchors[i]) continue;
    pull(i, graph.anchorWeight, Multiply(*graph.anchors[i], Conjugate(at->rotations[i])));
  }
  x = SolveFactored(lower, std::move(x));
  y = SolveFactored(lower, std::move(y));
  z = SolveFactored(lower, std::move(z));

  double largestMoveDeg = 0.0;
  for (size_t i = 0; i < n; ++i) {
    const Quat turn = Normalize(Quat{1.0, 0.5 * x[i], 0.5 * y[i], 0.5 * z[i]});
    at->rotations[i] = Normalize(Multiply(turn, at->rotations[i]));
    largestMoveDeg = std::max(largestMoveDeg, AngleBetween(Quat{}, turn) * kDegPerRad);
  }
  return largestMoveDeg;
}

// How far the answer leaves each edge it used.
void MeasureEdges(const Graph& graph, const Estimate& at, AveragedRotations* out) {
  std::vector<double> errors;
  errors.reserve(graph.edges.size());
  for (size_t k = 0; k < graph.edges.size(); ++k) {
    const RelativeRotation& edge = graph.edges[k];
    // One end answers for both: a believed edge is what puts its two frames in one piece.
    if (graph.believed[k] == 0 || at.placed[At(edge.from)] == 0) continue;
    const Quat solved =
        Normalize(Multiply(Conjugate(at.rotations[At(edge.to)]), at.rotations[At(edge.from)]));
    errors.push_back(AngleBetween(solved, graph.measured[k]) * kDegPerRad);
  }
  out->edgesUsed = static_cast<int32_t>(errors.size());
  if (errors.empty()) return;
  std::sort(errors.begin(), errors.end());
  const size_t half = errors.size() / 2;
  out->medianEdgeErrorDeg =
      (errors.size() % 2 == 1) ? errors[half] : (errors[half - 1] + errors[half]) * 0.5;
  out->maxEdgeErrorDeg = errors.back();
}

// The frames that rest on less than they seem to, each list ascending.
void NameWeakFrames(const Graph& graph, const std::vector<std::vector<int32_t>>& pieces, Estimate at,
                    AveragedRotations* out) {
  // A frame placed by a coin flip is averaged into its neighbours on every sweep after, so any frame
  // of its piece may sit where the coin left it (ADR 0073).
  for (const std::vector<int32_t>& piece : pieces) {
    const bool tied =
        std::any_of(piece.begin(), piece.end(), [&](int32_t i) { return at.tied[At(i)] != 0; });
    if (!tied) continue;
    for (const int32_t i : piece) at.tied[At(i)] = 1;
  }
  for (int32_t i = 0; i < graph.frames; ++i) {
    if (at.placed[At(i)] == 0) out->unplaced.push_back(i);
    if (at.tied[At(i)] != 0) out->ambiguous.push_back(i);
    if (at.placed[At(i)] != 0 && graph.incident[At(i)].empty()) out->priorOnly.push_back(i);
  }
}

}  // namespace

AveragedRotations AverageRotations(std::span<const RelativeRotation> edges,
                                   std::span<const Quat> anchors, double anchorWeight) {
  const std::optional<Graph> graph = ReadGraph(edges, anchors, anchorWeight);
  if (!graph) return AveragedRotations{};

  AveragedRotations out;
  for (const std::optional<Quat>& anchor : graph->anchors) out.anchorsUsed += anchor ? 1 : 0;
  // With none there is no frame to begin at, and every frame would come back unplaced on a valid answer.
  if (out.anchorsUsed == 0) return AveragedRotations{};

  Estimate at = PlaceFromAnchors(*graph);
  const std::vector<std::vector<int32_t>> pieces = Pieces(*graph, at);
  const std::vector<std::vector<char>> echo = Echoes(*graph, at);
  const std::vector<double> lower = FactorWeights(*graph, at, pieces);
  while (out.sweeps < kMaxSweeps && !out.converged) {
    const std::optional<double> moved = AverageFrames(*graph, echo, &at);
    if (!moved) return AveragedRotations{};
    double largestMoveDeg = *moved;
    // Anchors that weigh nothing have placed the frames, and are not asked again.
    if (anchorWeight > 0.0) {
      const std::optional<double> turned = TurnPiecesToAnchors(*graph, pieces, &at);
      if (!turned) return AveragedRotations{};
      largestMoveDeg = std::max(largestMoveDeg, *turned);
    }
    largestMoveDeg = std::max(largestMoveDeg, TurnTogether(*graph, lower, &at));
    ++out.sweeps;
    out.converged = largestMoveDeg < kSettledDeg;
  }

  MeasureEdges(*graph, at, &out);
  NameWeakFrames(*graph, pieces, at, &out);
  out.pieces = static_cast<int32_t>(pieces.size());
  out.rotations = std::move(at.rotations);
  out.valid = true;
  return out;
}

}  // namespace sphanorama
