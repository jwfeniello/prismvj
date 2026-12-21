// Projection-mapping maths (docs/cpp-port-plan.md, milestone 1F): a port of
// reference/output/geometry.js. Homographies, warp grids, slice meshes, polygon
// triangulation and snapping; no GPU code. tests/output-geometry.test.mjs runs
// against this through native/spec (PRISM_IMPL=native).
#pragma once

#include <array>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace prism::output {

struct Point {
  double x = 0, y = 0;
};
using Mat3 = std::array<double, 9>;  // row-major
constexpr Mat3 kIdentity3{1, 0, 0, 0, 1, 0, 0, 0, 1};

struct Rect {
  double x = 0, y = 0, width = 0, height = 0;
};
struct PathPoint {
  double x = 0, y = 0;
  std::optional<Point> in, out;  // bezier handle offsets relative to the point
};
struct WarpPoint {
  double x = 0, y = 0;
  std::optional<Point> hu, hv;  // explicit bezier tangents
};
struct Warp {
  std::string mode = "none";  // none, perspective, grid, bezier
  int cols = 2, rows = 2;
  std::vector<WarpPoint> points;
};
struct SliceInput {
  Rect rect;
  double rotation = 0;
  bool flipH = false, flipV = false;
  std::vector<Point> points;  // polygon slices
};
struct Slice {
  std::string type = "slice";  // slice or polygon
  SliceInput input;
  std::vector<Point> corners;   // output corner pin [TL, TR, BR, BL]
  std::vector<Point> outPoints; // polygon output points
  std::optional<Warp> warp;
  std::string signature;        // sliceSignature(), computed by the caller from the source data
};

std::optional<std::vector<double>> solveLinear(std::vector<std::vector<double>> matrix, const std::vector<double>& vector);
std::optional<Mat3> homographyFromPoints(const std::vector<Point>& src, const std::vector<Point>& dst);
std::optional<Mat3> quadHomography(const std::vector<Point>& corners);
Point applyHomography(const Mat3& h, double x, double y);
Mat3 multiplyMat3(const Mat3& a, const Mat3& b);
std::optional<Mat3> invertHomography(const Mat3& h);

struct Tangents {
  std::vector<Point> hu, hv;
};
Tangents warpTangents(const Warp& warp);
using WarpEvaluator = std::function<Point(double u, double v)>;
// Identity unless the warp is a grid or bezier warp.
WarpEvaluator createWarpEvaluator(const Warp* warp);

Point inputPoint(const SliceInput& input, double u, double v);
std::vector<Point> rectToPolygon(const Rect& rect, double rotation = 0);
Rect polygonBounds(const std::vector<Point>& points);

double polygonArea(const std::vector<Point>& points);
bool pointInPolygon(Point point, const std::vector<Point>& polygon);
bool segmentsIntersect(Point p1, Point p2, Point p3, Point p4);
bool isSimplePolygon(const std::vector<Point>& points);
// Ear clipping: triangle indices, or nothing for self-intersecting or
// degenerate shapes.
std::optional<std::vector<std::uint32_t>> triangulate(const std::vector<Point>& points);
double triangleArea(const std::vector<Point>& points, const std::vector<std::uint32_t>& indices);
std::vector<Point> flattenPath(const std::vector<PathPoint>& points, const std::string& mode = "linear", int segments = 16);

struct Snap {
  double value;
  bool snapped;
};
Snap snapValue(double value, const std::vector<double>& targets, double threshold);
Point snapPoint(Point point, const std::vector<double>& xs, const std::vector<double>& ys, double threshold = 8);
Rect snapRect(const Rect& rect, const std::vector<double>& xs, const std::vector<double>& ys, double threshold = 8);
double roundTo(double value, double step = 1);

struct Mesh {
  bool valid = false;
  std::vector<double> positions, uvs, locals;  // pairs
  std::vector<std::uint32_t> indices;
  bool wideIndices = false;  // Uint32Array in JavaScript (more than 65535 vertices)
  Mat3 matrix = kIdentity3;
  std::size_t vertexCount = 0;
  std::string signature;
};
Mesh buildSliceMesh(const Slice& slice, double subdivisions = 8);
std::vector<double> meshScreenPositions(const std::vector<double>& positions, const Mat3& matrix);
std::vector<Point> sliceOutputOutline(const Slice& slice, int steps = 8);
std::vector<Point> sliceInputOutline(const Slice& slice);

// JavaScript's Math.round (halves toward +infinity).
double jsRound(double value);

}  // namespace prism::output
