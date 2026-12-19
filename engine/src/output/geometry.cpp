#include "output/geometry.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <map>
#include <memory>

namespace prism::output {

namespace {
constexpr double kEps = 1e-9;
constexpr double kPi = 3.14159265358979323846;
const std::vector<Point> kUnitSquare{{0, 0}, {1, 0}, {1, 1}, {0, 1}};

double cross(Point o, Point a, Point b) { return (a.x - o.x) * (b.y - o.y) - (a.y - o.y) * (b.x - o.x); }
std::array<double, 4> bern(double t) {
  const double s = 1 - t;
  return {s * s * s, 3 * s * s * t, 3 * s * t * t, t * t * t};
}
bool inTriangle(Point p, Point a, Point b, Point c) { return cross(a, b, p) >= -kEps && cross(b, c, p) >= -kEps && cross(c, a, p) >= -kEps; }
bool warped(const Warp* warp) { return warp && (warp->mode == "grid" || warp->mode == "bezier"); }
}  // namespace

double jsRound(double value) { return std::floor(value + 0.5); }

// Gaussian elimination with partial pivoting.
std::optional<std::vector<double>> solveLinear(std::vector<std::vector<double>> a, const std::vector<double>& vector) {
  const std::size_t n = vector.size();
  for (std::size_t i = 0; i < n; ++i) { a[i].resize(n); a[i].push_back(vector[i]); }
  for (std::size_t col = 0; col < n; ++col) {
    std::size_t pivot = col;
    for (std::size_t row = col + 1; row < n; ++row) if (std::abs(a[row][col]) > std::abs(a[pivot][col])) pivot = row;
    if (std::abs(a[pivot][col]) < 1e-12) return std::nullopt;
    std::swap(a[col], a[pivot]);
    for (std::size_t row = col + 1; row < n; ++row) {
      const double factor = a[row][col] / a[col][col];
      if (!factor) continue;
      for (std::size_t k = col; k <= n; ++k) a[row][k] -= factor * a[col][k];
    }
  }
  std::vector<double> x(n, 0);
  for (std::size_t r = n; r-- > 0;) {
    double sum = a[r][n];
    for (std::size_t k = r + 1; k < n; ++k) sum -= a[r][k] * x[k];
    x[r] = sum / a[r][r];
  }
  return x;
}

std::optional<Mat3> homographyFromPoints(const std::vector<Point>& src, const std::vector<Point>& dst) {
  if (src.size() != 4 || dst.size() != 4) return std::nullopt;
  std::vector<std::vector<double>> rows;
  std::vector<double> values;
  for (std::size_t i = 0; i < 4; ++i) {
    const double x = src[i].x, y = src[i].y, u = dst[i].x, v = dst[i].y;
    rows.push_back({x, y, 1, 0, 0, 0, -u * x, -u * y});
    values.push_back(u);
    rows.push_back({0, 0, 0, x, y, 1, -v * x, -v * y});
    values.push_back(v);
  }
  const auto h = solveLinear(rows, values);
  if (!h || !std::all_of(h->begin(), h->end(), [](double value) { return std::isfinite(value); })) return std::nullopt;
  Mat3 H{(*h)[0], (*h)[1], (*h)[2], (*h)[3], (*h)[4], (*h)[5], (*h)[6], (*h)[7], 1};
  // Keep w positive inside the source quad so clip-space w is never negative.
  Point c;
  for (const Point& p : src) { c.x += p.x / 4; c.y += p.y / 4; }
  if (H[6] * c.x + H[7] * c.y + H[8] < 0) for (double& value : H) value = -value;
  return H;
}

std::optional<Mat3> quadHomography(const std::vector<Point>& corners) { return homographyFromPoints(kUnitSquare, corners); }

Point applyHomography(const Mat3& H, double x, double y) {
  const double w = H[6] * x + H[7] * y + H[8];
  return {(H[0] * x + H[1] * y + H[2]) / w, (H[3] * x + H[4] * y + H[5]) / w};
}

Mat3 multiplyMat3(const Mat3& A, const Mat3& B) {
  Mat3 out{};
  for (int r = 0; r < 3; ++r)
    for (int c = 0; c < 3; ++c) out[r * 3 + c] = A[r * 3] * B[c] + A[r * 3 + 1] * B[3 + c] + A[r * 3 + 2] * B[6 + c];
  return out;
}

std::optional<Mat3> invertHomography(const Mat3& H) {
  const auto [a, b, c, d, e, f, g, h, i] = H;
  const double A = e * i - f * h, B = -(d * i - f * g), Cc = d * h - e * g;
  const double det = a * A + b * B + c * Cc;
  if (std::abs(det) < 1e-15) return std::nullopt;
  return Mat3{A / det, -(b * i - c * h) / det, (b * f - c * e) / det, B / det, (a * i - c * g) / det, -(a * f - c * d) / det, Cc / det, -(a * h - b * g) / det, (a * e - b * d) / det};
}

// Bezier warp tangents per grid point: the point's own handle, otherwise a
// Catmull-Rom style tangent from its neighbours.
Tangents warpTangents(const Warp& warp) {
  const int cols = warp.cols, rows = warp.rows;
  auto P = [&](int i, int j) -> const WarpPoint& { return warp.points[static_cast<std::size_t>(j * cols + i)]; };
  auto tangent = [&](int i, int j, bool alongU) -> Point {
    const WarpPoint& p = P(i, j);
    const auto& handle = alongU ? p.hu : p.hv;
    if (handle) return *handle;
    const int count = alongU ? cols : rows, k = alongU ? i : j;
    auto at = [&](int n) -> const WarpPoint& { return alongU ? P(n, j) : P(i, n); };
    const WarpPoint& prev = at(std::max(0, k - 1));
    const WarpPoint& next = at(std::min(count - 1, k + 1));
    const double span = (std::min(count - 1, k + 1) - std::max(0, k - 1)) * 3.0;
    return {(next.x - prev.x) / span, (next.y - prev.y) / span};
  };
  Tangents out;
  for (std::size_t n = 0; n < warp.points.size(); ++n) {
    const int i = static_cast<int>(n) % cols, j = static_cast<int>(n) / cols;
    out.hu.push_back(tangent(i, j, true));
    out.hv.push_back(tangent(i, j, false));
  }
  return out;
}

WarpEvaluator createWarpEvaluator(const Warp* warp) {
  if (!warped(warp)) return [](double u, double v) { return Point{u, v}; };
  auto shared = std::make_shared<const Warp>(*warp);
  const int cols = shared->cols, rows = shared->rows;
  auto cell = [](double t, int count) {
    const double f = std::min(std::max(t, 0.0), 1.0) * (count - 1);
    const int i = std::min(count - 2, static_cast<int>(std::floor(f)));
    return std::pair<int, double>{i, t * (count - 1) - i};
  };
  if (shared->mode == "grid") {
    return [shared, cols, rows, cell](double u, double v) {
      const auto [i, s] = cell(u, cols);
      const auto [j, t] = cell(v, rows);
      auto P = [&](int x, int y) -> const WarpPoint& { return shared->points[static_cast<std::size_t>(y * cols + x)]; };
      const WarpPoint &a = P(i, j), &b = P(i + 1, j), &c = P(i, j + 1), &d = P(i + 1, j + 1);
      return Point{(1 - t) * ((1 - s) * a.x + s * b.x) + t * ((1 - s) * c.x + s * d.x), (1 - t) * ((1 - s) * a.y + s * b.y) + t * ((1 - s) * c.y + s * d.y)};
    };
  }
  auto tangents = std::make_shared<const Tangents>(warpTangents(*shared));
  using Net = std::array<std::array<Point, 4>, 4>;
  auto patches = std::make_shared<std::map<int, Net>>();
  return [shared, tangents, patches, cols, rows, cell](double u, double v) {
    const auto [i, s] = cell(u, cols);
    const auto [j, t] = cell(v, rows);
    const int key = j * cols + i;
    auto found = patches->find(key);
    if (found == patches->end()) {
      const auto k00 = static_cast<std::size_t>(key), k10 = k00 + 1, k01 = k00 + static_cast<std::size_t>(cols), k11 = k01 + 1;
      auto p = [&](std::size_t k) { return Point{shared->points[k].x, shared->points[k].y}; };
      const auto& hu = tangents->hu;
      const auto& hv = tangents->hv;
      auto add = [](Point a, std::initializer_list<std::pair<double, Point>> terms) {
        for (const auto& [scale, vec] : terms) { a.x += scale * vec.x; a.y += scale * vec.y; }
        return a;
      };
      Net net{{
          {p(k00), add(p(k00), {{1, hv[k00]}}), add(p(k01), {{-1, hv[k01]}}), p(k01)},
          {add(p(k00), {{1, hu[k00]}}), add(p(k00), {{1, hu[k00]}, {1, hv[k00]}}), add(p(k01), {{1, hu[k01]}, {-1, hv[k01]}}), add(p(k01), {{1, hu[k01]}})},
          {add(p(k10), {{-1, hu[k10]}}), add(p(k10), {{-1, hu[k10]}, {1, hv[k10]}}), add(p(k11), {{-1, hu[k11]}, {-1, hv[k11]}}), add(p(k11), {{-1, hu[k11]}})},
          {p(k10), add(p(k10), {{1, hv[k10]}}), add(p(k11), {{-1, hv[k11]}}), p(k11)},
      }};
      found = patches->emplace(key, net).first;
    }
    const Net& net = found->second;
    const auto bu = bern(s), bv = bern(t);
    double x = 0, y = 0;
    for (int a = 0; a < 4; ++a)
      for (int b = 0; b < 4; ++b) {
        const double w = bu[a] * bv[b];
        x += w * net[a][b].x;
        y += w * net[a][b].y;
      }
    return Point{x, y};
  };
}

Point inputPoint(const SliceInput& input, double u, double v) {
  const double fu = input.flipH ? 1 - u : u, fv = input.flipV ? 1 - v : v;
  const Rect& r = input.rect;
  const double rad = input.rotation * kPi / 180, c = std::cos(rad), s = std::sin(rad);
  const double dx = (fu - 0.5) * r.width, dy = (fv - 0.5) * r.height;
  return {r.x + r.width / 2 + dx * c - dy * s, r.y + r.height / 2 + dx * s + dy * c};
}

std::vector<Point> rectToPolygon(const Rect& rect, double rotation) {
  SliceInput input;
  input.rect = rect;
  input.rotation = rotation;
  std::vector<Point> out;
  for (const Point& corner : kUnitSquare) out.push_back(inputPoint(input, corner.x, corner.y));
  return out;
}

Rect polygonBounds(const std::vector<Point>& points) {
  if (points.empty()) return {};
  double minX = INFINITY, minY = INFINITY, maxX = -INFINITY, maxY = -INFINITY;
  for (const Point& p : points) { minX = std::min(minX, p.x); minY = std::min(minY, p.y); maxX = std::max(maxX, p.x); maxY = std::max(maxY, p.y); }
  return {minX, minY, maxX - minX, maxY - minY};
}

double polygonArea(const std::vector<Point>& points) {
  double area = 0;
  for (std::size_t i = 0, n = points.size(); i < n; ++i) {
    const Point &a = points[i], &b = points[(i + 1) % n];
    area += a.x * b.y - b.x * a.y;
  }
  return area / 2;
}

bool pointInPolygon(Point point, const std::vector<Point>& polygon) {
  bool inside = false;
  for (std::size_t i = 0, j = polygon.empty() ? 0 : polygon.size() - 1; i < polygon.size(); j = i++) {
    const Point &a = polygon[i], &b = polygon[j];
    if ((a.y > point.y) != (b.y > point.y) && point.x < (b.x - a.x) * (point.y - a.y) / (b.y - a.y) + a.x) inside = !inside;
  }
  return inside;
}

bool segmentsIntersect(Point p1, Point p2, Point p3, Point p4) {
  const double d1 = cross(p3, p4, p1), d2 = cross(p3, p4, p2), d3 = cross(p1, p2, p3), d4 = cross(p1, p2, p4);
  return ((d1 > kEps && d2 < -kEps) || (d1 < -kEps && d2 > kEps)) && ((d3 > kEps && d4 < -kEps) || (d3 < -kEps && d4 > kEps));
}

bool isSimplePolygon(const std::vector<Point>& points) {
  const std::size_t n = points.size();
  if (n < 3) return false;
  for (std::size_t i = 0; i < n; ++i)
    for (std::size_t j = i + 1; j < n; ++j) {
      if (j == i + 1 || (i == 0 && j == n - 1)) continue;
      if (segmentsIntersect(points[i], points[(i + 1) % n], points[j], points[(j + 1) % n])) return false;
    }
  return true;
}

std::optional<std::vector<std::uint32_t>> triangulate(const std::vector<Point>& points) {
  const std::size_t n = points.size();
  if (n < 3 || !isSimplePolygon(points) || std::abs(polygonArea(points)) < kEps) return std::nullopt;
  std::vector<std::uint32_t> ring(n);
  for (std::size_t i = 0; i < n; ++i) ring[i] = static_cast<std::uint32_t>(i);
  if (polygonArea(points) < 0) std::reverse(ring.begin(), ring.end());
  std::vector<std::uint32_t> out;
  std::size_t guard = 0;
  while (ring.size() > 3 && guard++ < n * n) {
    bool clipped = false;
    for (std::size_t k = 0; k < ring.size(); ++k) {
      const std::uint32_t ia = ring[(k + ring.size() - 1) % ring.size()], ib = ring[k], ic = ring[(k + 1) % ring.size()];
      const Point &a = points[ia], &b = points[ib], &c = points[ic];
      if (cross(a, b, c) <= kEps) continue;
      bool ear = true;
      for (std::uint32_t other : ring) {
        if (other == ia || other == ib || other == ic) continue;
        if (inTriangle(points[other], a, b, c)) { ear = false; break; }
      }
      if (!ear) continue;
      out.insert(out.end(), {ia, ib, ic});
      ring.erase(ring.begin() + static_cast<std::ptrdiff_t>(k));
      clipped = true;
      break;
    }
    if (!clipped) {
      // Remove a collinear vertex (zero-area ear) or give up.
      std::ptrdiff_t found = -1;
      for (std::size_t idx = 0; idx < ring.size(); ++idx) {
        const Point& prev = points[ring[(idx + ring.size() - 1) % ring.size()]];
        const Point& next = points[ring[(idx + 1) % ring.size()]];
        if (std::abs(cross(prev, points[ring[idx]], next)) <= kEps) { found = static_cast<std::ptrdiff_t>(idx); break; }
      }
      if (found < 0) return std::nullopt;
      ring.erase(ring.begin() + found);
    }
  }
  if (ring.size() == 3 && std::abs(cross(points[ring[0]], points[ring[1]], points[ring[2]])) > kEps) out.insert(out.end(), {ring[0], ring[1], ring[2]});
  if (out.empty()) return std::nullopt;
  return out;
}

double triangleArea(const std::vector<Point>& points, const std::vector<std::uint32_t>& indices) {
  double area = 0;
  for (std::size_t i = 0; i + 2 < indices.size(); i += 3) area += std::abs(cross(points[indices[i]], points[indices[i + 1]], points[indices[i + 2]])) / 2;
  return area;
}

std::vector<Point> flattenPath(const std::vector<PathPoint>& points, const std::string& mode, int segments) {
  std::vector<Point> out;
  if (mode != "bezier") {
    for (const PathPoint& p : points) out.push_back({p.x, p.y});
    return out;
  }
  for (std::size_t i = 0; i < points.size(); ++i) {
    const PathPoint &a = points[i], &b = points[(i + 1) % points.size()];
    const Point c1{a.x + (a.out ? a.out->x : 0), a.y + (a.out ? a.out->y : 0)}, c2{b.x + (b.in ? b.in->x : 0), b.y + (b.in ? b.in->y : 0)};
    const bool straight = !a.out && !b.in;
    const int steps = straight ? 1 : segments;
    for (int s = 0; s < steps; ++s) {
      const auto w = bern(static_cast<double>(s) / steps);
      out.push_back({w[0] * a.x + w[1] * c1.x + w[2] * c2.x + w[3] * b.x, w[0] * a.y + w[1] * c1.y + w[2] * c2.y + w[3] * b.y});
    }
  }
  return out;
}

Snap snapValue(double value, const std::vector<double>& targets, double threshold) {
  std::optional<double> best;
  for (double target : targets)
    if (std::abs(target - value) <= threshold && (!best || std::abs(target - value) < std::abs(*best - value))) best = target;
  return best ? Snap{*best, true} : Snap{value, false};
}

Point snapPoint(Point point, const std::vector<double>& xs, const std::vector<double>& ys, double threshold) {
  return {snapValue(point.x, xs, threshold).value, snapValue(point.y, ys, threshold).value};
}

Rect snapRect(const Rect& rect, const std::vector<double>& xs, const std::vector<double>& ys, double threshold) {
  auto pick = [&](double start, double size, const std::vector<double>& targets) {
    std::optional<double> delta;
    for (double offset : {0.0, size / 2, size}) {
      const Snap r = snapValue(start + offset, targets, threshold);
      if (r.snapped && (!delta || std::abs(r.value - start - offset) < std::abs(*delta))) delta = r.value - start - offset;
    }
    return delta ? start + *delta : start;
  };
  Rect out = rect;
  out.x = pick(rect.x, rect.width, xs);
  out.y = pick(rect.y, rect.height, ys);
  return out;
}

double roundTo(double value, double step) { return jsRound(value / step) * step; }

Mesh buildSliceMesh(const Slice& slice, double subdivisions) {
  Mesh mesh;
  mesh.signature = slice.signature;
  if (slice.type == "polygon") {
    const auto& pts = slice.input.points;
    const auto& outPts = slice.outPoints;
    const auto indices = triangulate(pts);
    const Rect b = polygonBounds(pts);
    const double w = b.width ? b.width : 1, h = b.height ? b.height : 1;
    for (std::size_t i = 0; i < pts.size(); ++i) {
      const Point out = i < outPts.size() ? outPts[i] : Point{NAN, NAN};
      mesh.positions.insert(mesh.positions.end(), {out.x, out.y});
      mesh.uvs.push_back(slice.input.flipH ? b.x + b.width - (pts[i].x - b.x) : pts[i].x);
      mesh.uvs.push_back(slice.input.flipV ? b.y + b.height - (pts[i].y - b.y) : pts[i].y);
      mesh.locals.insert(mesh.locals.end(), {(pts[i].x - b.x) / w, (pts[i].y - b.y) / h});
    }
    mesh.valid = indices.has_value();
    if (indices) mesh.indices = *indices;
    mesh.vertexCount = pts.size();
    return mesh;
  }
  const auto H = quadHomography(slice.corners);
  const Warp* warp = slice.warp ? &*slice.warp : nullptr;
  const int sub = static_cast<int>(std::max(1.0, std::min(32.0, jsRound(subdivisions))));
  const int nu = warped(warp) ? (warp->cols - 1) * sub : 1, nv = warped(warp) ? (warp->rows - 1) * sub : 1;
  const WarpEvaluator evaluate = createWarpEvaluator(warp);
  const std::size_t count = static_cast<std::size_t>(nu + 1) * static_cast<std::size_t>(nv + 1);
  for (int j = 0; j <= nv; ++j)
    for (int i = 0; i <= nu; ++i) {
      const double u = static_cast<double>(i) / nu, v = static_cast<double>(j) / nv;
      const Point p = evaluate(u, v), q = inputPoint(slice.input, u, v);
      mesh.positions.insert(mesh.positions.end(), {p.x, p.y});
      mesh.uvs.insert(mesh.uvs.end(), {q.x, q.y});
      mesh.locals.insert(mesh.locals.end(), {u, v});
    }
  mesh.wideIndices = count > 65535;
  for (int j = 0; j < nv; ++j)
    for (int i = 0; i < nu; ++i) {
      const auto a = static_cast<std::uint32_t>(j * (nu + 1) + i), b = a + 1, c = a + static_cast<std::uint32_t>(nu) + 1, d = c + 1;
      mesh.indices.insert(mesh.indices.end(), {a, b, d, a, d, c});
    }
  mesh.valid = H.has_value();
  mesh.matrix = H ? *H : kIdentity3;
  mesh.vertexCount = count;
  return mesh;
}

std::vector<double> meshScreenPositions(const std::vector<double>& positions, const Mat3& matrix) {
  std::vector<double> out(positions.size());
  for (std::size_t i = 0; i + 1 < out.size(); i += 2) {
    const Point p = applyHomography(matrix, positions[i], positions[i + 1]);
    out[i] = p.x;
    out[i + 1] = p.y;
  }
  return out;
}

std::vector<Point> sliceOutputOutline(const Slice& slice, int steps) {
  if (slice.type == "polygon") return slice.outPoints;
  const auto H = quadHomography(slice.corners);
  if (!H) return slice.corners;
  const Warp* warp = slice.warp ? &*slice.warp : nullptr;
  const WarpEvaluator evaluate = createWarpEvaluator(warp);
  const int n = warped(warp) ? std::max(steps, (std::max(warp->cols, warp->rows) - 1) * 4) : 1;
  std::vector<std::pair<double, double>> border;
  for (int i = 0; i < n; ++i) border.emplace_back(static_cast<double>(i) / n, 0);
  for (int i = 0; i < n; ++i) border.emplace_back(1, static_cast<double>(i) / n);
  for (int i = 0; i < n; ++i) border.emplace_back(1 - static_cast<double>(i) / n, 1);
  for (int i = 0; i < n; ++i) border.emplace_back(0, 1 - static_cast<double>(i) / n);
  std::vector<Point> out;
  for (const auto& [u, v] : border) {
    const Point p = evaluate(u, v);
    out.push_back(applyHomography(*H, p.x, p.y));
  }
  return out;
}

std::vector<Point> sliceInputOutline(const Slice& slice) {
  return slice.type == "polygon" ? slice.input.points : rectToPolygon(slice.input.rect, slice.input.rotation);
}

}  // namespace prism::output
