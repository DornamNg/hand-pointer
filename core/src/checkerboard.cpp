#include "hand_pointer/checkerboard.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <limits>
#include <map>
#include <set>
#include <utility>
#include <vector>

#include <Eigen/Dense>

namespace hand_pointer {
namespace {

constexpr double kPi = 3.14159265358979323846;

// ---------------------------------------------------------------------------
// Small image helpers
// ---------------------------------------------------------------------------

struct FloatImage {
    int width = 0;
    int height = 0;
    std::vector<float> data;

    float at(int x, int y) const {
        return data[static_cast<std::size_t>(y) *
                        static_cast<std::size_t>(width) +
                    static_cast<std::size_t>(x)];
    }
    float& at(int x, int y) {
        return data[static_cast<std::size_t>(y) *
                        static_cast<std::size_t>(width) +
                    static_cast<std::size_t>(x)];
    }
    float clamped(int x, int y) const {
        return at(std::clamp(x, 0, width - 1), std::clamp(y, 0, height - 1));
    }
};

FloatImage to_float(const GrayView& view) {
    FloatImage image;
    image.width = view.width;
    image.height = view.height;
    image.data.resize(static_cast<std::size_t>(view.width) *
                      static_cast<std::size_t>(view.height));
    for (int y = 0; y < view.height; ++y) {
        const std::uint8_t* row =
            view.pixels +
            static_cast<std::size_t>(y) * static_cast<std::size_t>(view.stride);
        for (int x = 0; x < view.width; ++x) {
            image.at(x, y) = static_cast<float>(row[x]);
        }
    }
    return image;
}

std::vector<float> gaussian_kernel(double sigma) {
    const int radius = std::max(1, static_cast<int>(std::ceil(3.0 * sigma)));
    std::vector<float> kernel(static_cast<std::size_t>(2 * radius + 1));
    double sum = 0.0;
    for (int i = -radius; i <= radius; ++i) {
        const double value =
            std::exp(-0.5 * static_cast<double>(i * i) / (sigma * sigma));
        kernel[static_cast<std::size_t>(i + radius)] = static_cast<float>(value);
        sum += value;
    }
    for (auto& value : kernel) {
        value = static_cast<float>(value / sum);
    }
    return kernel;
}

FloatImage blur(const FloatImage& image, double sigma) {
    if (!(sigma > 0.0)) {
        return image;
    }
    const std::vector<float> kernel = gaussian_kernel(sigma);
    const int radius = static_cast<int>(kernel.size() / 2);

    FloatImage horizontal;
    horizontal.width = image.width;
    horizontal.height = image.height;
    horizontal.data.assign(image.data.size(), 0.0f);
    for (int y = 0; y < image.height; ++y) {
        for (int x = 0; x < image.width; ++x) {
            float sum = 0.0f;
            for (int k = -radius; k <= radius; ++k) {
                sum += kernel[static_cast<std::size_t>(k + radius)] *
                       image.clamped(x + k, y);
            }
            horizontal.at(x, y) = sum;
        }
    }

    FloatImage vertical;
    vertical.width = image.width;
    vertical.height = image.height;
    vertical.data.assign(image.data.size(), 0.0f);
    for (int y = 0; y < image.height; ++y) {
        for (int x = 0; x < image.width; ++x) {
            float sum = 0.0f;
            for (int k = -radius; k <= radius; ++k) {
                sum += kernel[static_cast<std::size_t>(k + radius)] *
                       horizontal.clamped(x, y + k);
            }
            vertical.at(x, y) = sum;
        }
    }
    return vertical;
}

// A checkerboard X junction is a saddle point of intensity, so the Hessian has
// one positive and one negative eigenvalue there: det(H) < 0. Ridges and blobs
// have det(H) > 0 and flat areas have det(H) ~ 0, so a negated determinant is
// already a selective response. No orientation histogram, no template, no
// "cornerness" threshold.
FloatImage saddle_response(const FloatImage& image) {
    FloatImage response;
    response.width = image.width;
    response.height = image.height;
    response.data.assign(image.data.size(), 0.0f);

    for (int y = 1; y + 1 < image.height; ++y) {
        for (int x = 1; x + 1 < image.width; ++x) {
            const float ixx =
                image.at(x - 1, y) - 2.0f * image.at(x, y) + image.at(x + 1, y);
            const float iyy =
                image.at(x, y - 1) - 2.0f * image.at(x, y) + image.at(x, y + 1);
            const float ixy =
                0.25f * (image.at(x + 1, y + 1) - image.at(x + 1, y - 1) -
                         image.at(x - 1, y + 1) + image.at(x - 1, y - 1));
            response.at(x, y) = -(ixx * iyy - ixy * ixy);
        }
    }
    return response;
}

FloatImage gradient_x(const FloatImage& image) {
    FloatImage out;
    out.width = image.width;
    out.height = image.height;
    out.data.assign(image.data.size(), 0.0f);
    for (int y = 0; y < image.height; ++y) {
        for (int x = 0; x < image.width; ++x) {
            out.at(x, y) =
                0.5f * (image.clamped(x + 1, y) - image.clamped(x - 1, y));
        }
    }
    return out;
}

FloatImage gradient_y(const FloatImage& image) {
    FloatImage out;
    out.width = image.width;
    out.height = image.height;
    out.data.assign(image.data.size(), 0.0f);
    for (int y = 0; y < image.height; ++y) {
        for (int x = 0; x < image.width; ++x) {
            out.at(x, y) =
                0.5f * (image.clamped(x, y + 1) - image.clamped(x, y - 1));
        }
    }
    return out;
}

// Least-squares quadratic over the 5x5 patch around a candidate, then the
// analytic vertex. Only used to bring the estimate within roughly half a pixel
// before the gradient iteration takes over.
Eigen::Vector2d quadratic_vertex(const FloatImage& response,
                                 Eigen::Vector2d center) {
    const int cx = static_cast<int>(std::lround(center.x()));
    const int cy = static_cast<int>(std::lround(center.y()));
    constexpr int kHalf = 2;
    constexpr int kTerms = 6;

    Eigen::Matrix<double, kTerms, kTerms> normal =
        Eigen::Matrix<double, kTerms, kTerms>::Zero();
    Eigen::Matrix<double, kTerms, 1> rhs =
        Eigen::Matrix<double, kTerms, 1>::Zero();

    for (int dy = -kHalf; dy <= kHalf; ++dy) {
        for (int dx = -kHalf; dx <= kHalf; ++dx) {
            const int x = cx + dx;
            const int y = cy + dy;
            if (x < 0 || y < 0 || x >= response.width || y >= response.height) {
                continue;
            }
            Eigen::Matrix<double, kTerms, 1> basis;
            basis << 1.0, dx, dy, dx * dx, dx * dy, dy * dy;
            normal += basis * basis.transpose();
            rhs += static_cast<double>(response.at(x, y)) * basis;
        }
    }

    const Eigen::Matrix<double, kTerms, 1> coefficients =
        normal.ldlt().solve(rhs);
    if (!coefficients.allFinite()) {
        return center;
    }

    Eigen::Matrix2d hessian;
    hessian << 2.0 * coefficients(3), coefficients(4), coefficients(4),
        2.0 * coefficients(5);
    if (std::abs(hessian.determinant()) < 1e-9) {
        return center;
    }
    const Eigen::Vector2d gradient(coefficients(1), coefficients(2));
    Eigen::Vector2d offset = -hessian.inverse() * gradient;
    if (!offset.allFinite()) {
        return center;
    }
    offset.x() = std::clamp(offset.x(), -0.75, 0.75);
    offset.y() = std::clamp(offset.y(), -0.75, 0.75);
    return center + offset;
}

// Forstner style refinement: the point c minimising sum_w (g(p) . (p - c))^2.
// Around a symmetric X junction the gradient pattern is symmetric about the
// true corner, so c lands on it without bias from the blur. Bails out to the
// quadratic estimate when the structure tensor is degenerate.
Eigen::Vector2d refine_subpixel(const FloatImage& gx,
                                const FloatImage& gy,
                                Eigen::Vector2d estimate,
                                const CheckerboardOptions& options) {
    const int radius = std::max(2, options.refinement_window_px);
    const double sigma = std::max(1.0, 0.5 * static_cast<double>(radius));
    Eigen::Vector2d current = estimate;

    for (int iteration = 0; iteration < options.refinement_iterations;
         ++iteration) {
        Eigen::Matrix2d tensor = Eigen::Matrix2d::Zero();
        Eigen::Vector2d moment = Eigen::Vector2d::Zero();

        const int cx = static_cast<int>(std::lround(current.x()));
        const int cy = static_cast<int>(std::lround(current.y()));
        for (int dy = -radius; dy <= radius; ++dy) {
            for (int dx = -radius; dx <= radius; ++dx) {
                const int x = cx + dx;
                const int y = cy + dy;
                if (x < 0 || y < 0 || x >= gx.width || y >= gx.height) {
                    continue;
                }
                const double px = static_cast<double>(x) - current.x();
                const double py = static_cast<double>(y) - current.y();
                const double weight =
                    std::exp(-0.5 * (px * px + py * py) / (sigma * sigma));
                const Eigen::Vector2d gradient(gx.at(x, y), gy.at(x, y));
                const Eigen::Matrix2d outer = gradient * gradient.transpose();
                tensor += weight * outer;
                moment += weight * (outer * Eigen::Vector2d(x, y));
            }
        }

        const double trace = tensor.trace();
        if (!(trace > 0.0)) {
            break;
        }
        if (!(tensor.determinant() > 1e-3 * trace * trace * 0.25)) {
            break;  // gradients nearly parallel: an edge, not a corner
        }

        const Eigen::Vector2d next = tensor.inverse() * moment;
        if (!next.allFinite()) {
            break;
        }
        const double step = (next - current).norm();
        current = next;
        if (step < 0.01) {
            break;
        }
        if (step > 2.0) {
            return estimate;  // the window lost the corner
        }
    }
    return current;
}

// ---------------------------------------------------------------------------
// Lattice growth
// ---------------------------------------------------------------------------

using LatticeKey = std::pair<int, int>;
using LatticeGrid = std::map<LatticeKey, int>;  // lattice -> point index

struct LatticeMap {
    // 3 = affine, 6 = full quadratic. Quadratic needs six points, so the walk
    // starts affine on the nine seed points and upgrades as soon as it can.
    int terms = 0;
    Eigen::Matrix<double, 6, 1> cx = Eigen::Matrix<double, 6, 1>::Zero();
    Eigen::Matrix<double, 6, 1> cy = Eigen::Matrix<double, 6, 1>::Zero();

    Eigen::Vector2d evaluate(double i, double j) const {
        Eigen::Matrix<double, 6, 1> basis;
        basis << 1.0, i, j, i * i, i * j, j * j;
        const Eigen::VectorXd used = basis.head(terms);
        return Eigen::Vector2d(cx.head(terms).dot(used),
                               cy.head(terms).dot(used));
    }
};

// A quadratic map handles the fisheye warp far better than a homography. It is
// only valid away from the seed block, so the walk falls back to affine until
// six points exist.
bool fit_lattice_map(const LatticeGrid& grid,
                     const std::vector<Eigen::Vector2d>& points,
                     LatticeMap* map) {
    const int terms = grid.size() >= 6 ? 6 : (grid.size() >= 3 ? 3 : 0);
    if (terms == 0) {
        return false;
    }
    map->terms = terms;

    // Dynamic temporaries on purpose: mixing a fixed 6x6 with a runtime block
    // extent trips Eigen's resize assertions.
    Eigen::MatrixXd normal = Eigen::MatrixXd::Zero(terms, terms);
    Eigen::VectorXd rhs_x = Eigen::VectorXd::Zero(terms);
    Eigen::VectorXd rhs_y = Eigen::VectorXd::Zero(terms);

    for (const auto& entry : grid) {
        const double i = static_cast<double>(entry.first.first);
        const double j = static_cast<double>(entry.first.second);
        Eigen::Matrix<double, 6, 1> full;
        full << 1.0, i, j, i * i, i * j, j * j;
        const Eigen::VectorXd basis = full.head(terms);
        const Eigen::Vector2d& point =
            points[static_cast<std::size_t>(entry.second)];
        normal += basis * basis.transpose();
        rhs_x += point.x() * basis;
        rhs_y += point.y() * basis;
    }

    normal.diagonal().array() += 1e-9;
    const Eigen::VectorXd cx = normal.ldlt().solve(rhs_x);
    const Eigen::VectorXd cy = normal.ldlt().solve(rhs_y);
    if (!cx.allFinite() || !cy.allFinite()) {
        return false;
    }
    map->cx.setZero();
    map->cy.setZero();
    for (int index = 0; index < terms; ++index) {
        map->cx(index) = cx(index);
        map->cy(index) = cy(index);
    }
    return true;
}

bool sample_bilinear(const FloatImage& image,
                     const Eigen::Vector2d& point,
                     double* value) {
    if (point.x() < 0.0 || point.y() < 0.0 ||
        point.x() > image.width - 1.0 || point.y() > image.height - 1.0) {
        return false;
    }
    const int x0 = static_cast<int>(std::floor(point.x()));
    const int y0 = static_cast<int>(std::floor(point.y()));
    const int x1 = std::min(x0 + 1, image.width - 1);
    const int y1 = std::min(y0 + 1, image.height - 1);
    const double fx = point.x() - static_cast<double>(x0);
    const double fy = point.y() - static_cast<double>(y0);

    const double top = image.at(x0, y0) * (1.0 - fx) + image.at(x1, y0) * fx;
    const double bottom = image.at(x0, y1) * (1.0 - fx) + image.at(x1, y1) * fx;
    *value = top * (1.0 - fy) + bottom * fy;
    return true;
}

// A real checker corner has four alternating quadrants, so the two diagonal
// pairs each share a colour. The pattern boundary also produces saddle
// responses (a constant region on one side of a step is still a saddle), but it
// has three equal quadrants and therefore fails this test. Without it the
// lattice grows one spurious ring around every printed board.
bool looks_like_checker_corner(const FloatImage& image,
                               const Eigen::Vector2d& center,
                               const Eigen::Vector2d& step_i,
                               const Eigen::Vector2d& step_j) {
    constexpr double kFraction = 0.35;
    constexpr double kMinimumContrast = 12.0;

    double qpp = 0.0;
    double qpm = 0.0;
    double qmp = 0.0;
    double qmm = 0.0;
    if (!sample_bilinear(image, center + kFraction * (step_i + step_j), &qpp) ||
        !sample_bilinear(image, center + kFraction * (step_i - step_j), &qpm) ||
        !sample_bilinear(image, center + kFraction * (-step_i + step_j), &qmp) ||
        !sample_bilinear(image, center + kFraction * (-step_i - step_j), &qmm)) {
        return false;
    }

    const double first = 0.5 * (qpp + qmm);
    const double second = 0.5 * (qpm + qmp);
    const double contrast = std::abs(first - second);
    if (contrast < kMinimumContrast) {
        return false;
    }
    if (std::abs(qpp - qmm) > 0.4 * contrast) {
        return false;
    }
    if (std::abs(qpm - qmp) > 0.4 * contrast) {
        return false;
    }
    return true;
}

void prune_non_checker_corners(const FloatImage& image,
                               const std::vector<Eigen::Vector2d>& points,
                               LatticeGrid* grid) {
    LatticeMap map;
    if (!fit_lattice_map(*grid, points, &map)) {
        return;
    }

    std::vector<LatticeKey> rejected;
    for (const auto& entry : *grid) {
        const double i = static_cast<double>(entry.first.first);
        const double j = static_cast<double>(entry.first.second);
        const Eigen::Vector2d center =
            points[static_cast<std::size_t>(entry.second)];
        const Eigen::Vector2d step_i = map.evaluate(i + 1.0, j) - center;
        const Eigen::Vector2d step_j = map.evaluate(i, j + 1.0) - center;
        if (step_i.norm() < 1.0 || step_j.norm() < 1.0) {
            rejected.push_back(entry.first);
            continue;
        }
        if (!looks_like_checker_corner(image, center, step_i, step_j)) {
            rejected.push_back(entry.first);
        }
    }
    const LatticeGrid before = *grid;
    for (const LatticeKey& key : rejected) {
        grid->erase(key);
    }
    // A bad seed produces bad lattice directions, which would reject the whole
    // board. Never let this filter destroy a grid it cannot judge.
    if (grid->empty()) {
        *grid = before;
    }
}


// Seeds a block around `seed` without assuming any global lattice spacing.
// Every test below is a ratio (antipodal symmetry, shortest pair, angle), so a
// crop of spurious corners along the board border cannot poison the seed the
// way a "median nearest neighbour distance" estimate would.
bool seed_block(const std::vector<Eigen::Vector2d>& points,
                int seed,
                LatticeGrid* grid,
                std::set<int>* used) {
    const Eigen::Vector2d center = points[static_cast<std::size_t>(seed)];

    std::vector<std::pair<double, int>> by_distance;
    by_distance.reserve(points.size());
    for (int index = 0; index < static_cast<int>(points.size()); ++index) {
        if (index == seed) {
            continue;
        }
        by_distance.emplace_back(
            (points[static_cast<std::size_t>(index)] - center).norm(), index);
    }
    if (by_distance.size() < 4) {
        return false;
    }
    std::sort(by_distance.begin(), by_distance.end());

    const int take = std::min<int>(12, static_cast<int>(by_distance.size()));
    std::vector<int> neighbours;
    neighbours.reserve(static_cast<std::size_t>(take));
    for (int index = 0; index < take; ++index) {
        neighbours.push_back(by_distance[static_cast<std::size_t>(index)].second);
    }

    struct Pair {
        int a = -1;
        int b = -1;
        Eigen::Vector2d vector = Eigen::Vector2d::Zero();
        double cost = 0.0;
    };

    std::vector<Pair> pairs;
    for (std::size_t m = 0; m < neighbours.size(); ++m) {
        for (std::size_t n = m + 1; n < neighbours.size(); ++n) {
            const auto a = static_cast<std::size_t>(neighbours[m]);
            const auto b = static_cast<std::size_t>(neighbours[n]);
            const double length = (points[a] - points[b]).norm();
            if (!(length > 2.0)) {
                continue;
            }
            const double cost = (0.5 * (points[a] + points[b]) - center).norm();
            if (cost > 0.35 * length) {
                continue;  // not symmetric about the seed
            }
            Pair pair;
            pair.a = neighbours[m];
            pair.b = neighbours[n];
            pair.vector = 0.5 * (points[a] - points[b]);
            pair.cost = cost;
            pairs.push_back(pair);
        }
    }
    if (pairs.empty()) {
        return false;
    }

    // The lattice diagonal is sqrt(2) longer than an axis, so the shortest
    // antipodal vector is an axis.
    std::size_t first = 0;
    for (std::size_t index = 1; index < pairs.size(); ++index) {
        if (pairs[index].vector.norm() < pairs[first].vector.norm()) {
            first = index;
        }
    }
    const Pair axis_i = pairs[first];
    if (!(axis_i.vector.norm() > 1e-6)) {
        return false;
    }

    int second = -1;
    double best_cost = std::numeric_limits<double>::infinity();
    for (std::size_t index = 0; index < pairs.size(); ++index) {
        const Pair& candidate = pairs[index];
        if (candidate.a == axis_i.a || candidate.b == axis_i.a ||
            candidate.a == axis_i.b || candidate.b == axis_i.b) {
            continue;
        }
        const double length_ratio =
            candidate.vector.norm() / axis_i.vector.norm();
        if (length_ratio < 0.5 || length_ratio > 2.0) {
            continue;
        }
        const double cosine =
            std::abs(candidate.vector.normalized().dot(
                axis_i.vector.normalized()));
        // 55 degrees: a lattice diagonal sits at 45 degrees, so this admits
        // perspective foreshortening without ever taking the diagonal.
        if (cosine > std::cos(55.0 * kPi / 180.0)) {
            continue;
        }
        if (candidate.cost < best_cost) {
            best_cost = candidate.cost;
            second = static_cast<int>(index);
        }
    }
    if (second < 0) {
        return false;
    }
    const Pair axis_j = pairs[static_cast<std::size_t>(second)];

    grid->clear();
    used->clear();
    (*grid)[LatticeKey{0, 0}] = seed;
    (*grid)[LatticeKey{1, 0}] = axis_i.a;
    (*grid)[LatticeKey{-1, 0}] = axis_i.b;
    (*grid)[LatticeKey{0, 1}] = axis_j.a;
    (*grid)[LatticeKey{0, -1}] = axis_j.b;
    for (const auto& entry : *grid) {
        used->insert(entry.second);
    }

    // The four diagonals complete a nine-point block, so the walk can start
    // with the full quadratic map instead of an affine one.
    const double diagonal_length = (axis_i.vector + axis_j.vector).norm();
    if (diagonal_length > 1e-6) {
        for (const int side_i : {-1, 1}) {
            for (const int side_j : {-1, 1}) {
                const Eigen::Vector2d predicted =
                    center + static_cast<double>(side_i) * axis_i.vector +
                    static_cast<double>(side_j) * axis_j.vector;
                int best = -1;
                double best_distance = 0.4 * diagonal_length;
                for (int index = 0; index < static_cast<int>(points.size());
                     ++index) {
                    if (used->count(index) != 0) {
                        continue;
                    }
                    const double distance =
                        (points[static_cast<std::size_t>(index)] - predicted)
                            .norm();
                    if (distance < best_distance) {
                        best_distance = distance;
                        best = index;
                    }
                }
                if (best >= 0) {
                    (*grid)[LatticeKey{side_i, side_j}] = best;
                    used->insert(best);
                }
            }
        }
    }
    return true;
}

struct LatticeSpan {
    int min_i = 0;
    int max_i = 0;
    int min_j = 0;
    int max_j = 0;
    int area() const { return (max_i - min_i + 1) * (max_j - min_j + 1); }
};

LatticeSpan span_of(const LatticeGrid& grid) {
    LatticeSpan span;
    if (grid.empty()) {
        return span;
    }
    span.min_i = grid.begin()->first.first;
    span.max_i = span.min_i;
    span.min_j = grid.begin()->first.second;
    span.max_j = span.min_j;
    for (const auto& entry : grid) {
        span.min_i = std::min(span.min_i, entry.first.first);
        span.max_i = std::max(span.max_i, entry.first.first);
        span.min_j = std::min(span.min_j, entry.first.second);
        span.max_j = std::max(span.max_j, entry.first.second);
    }
    return span;
}

// A walk that drifts finds fewer and fewer of its predictions. Size alone
// therefore rewards exactly the wrong behaviour: a sparse 7x16 runaway covers
// more lattice slots than a clean 5x4 board. Weight by fill ratio squared so a
// dense, well-formed lattice always wins, and prefer more corners only among
// comparably dense candidates.
double lattice_score(const LatticeGrid& grid) {
    if (grid.empty()) {
        return 0.0;
    }
    const LatticeSpan span = span_of(grid);
    const double fill = static_cast<double>(grid.size()) /
                        static_cast<double>(span.area());
    return static_cast<double>(grid.size()) * fill * fill;
}

// Grow outwards: refit the lattice->pixel map, predict the next ring, snap each
// prediction to the nearest unused candidate. The tolerance is a fraction of
// the local spacing, so a wrong prediction cannot steal a neighbouring corner.
void grow_lattice(const std::vector<Eigen::Vector2d>& points,
                  LatticeGrid* grid,
                  std::set<int>* used) {
    for (int pass = 0; pass < 24; ++pass) {
        LatticeMap map;
        if (!fit_lattice_map(*grid, points, &map)) {
            return;
        }

        const LatticeGrid before = *grid;
        const LatticeSpan span = span_of(*grid);
        const int min_i = span.min_i;
        const int max_i = span.max_i;
        const int min_j = span.min_j;
        const int max_j = span.max_j;

        std::vector<LatticeKey> pending;
        for (int i = min_i - 1; i <= max_i + 1; ++i) {
            for (int j = min_j - 1; j <= max_j + 1; ++j) {
                const LatticeKey key{i, j};
                if (grid->count(key) == 0) {
                    pending.push_back(key);
                }
            }
        }
        std::sort(pending.begin(), pending.end(),
                  [](const LatticeKey& a, const LatticeKey& b) {
                      return a.first * a.first + a.second * a.second <
                             b.first * b.first + b.second * b.second;
                  });

        int added = 0;
        for (const LatticeKey& key : pending) {
            const Eigen::Vector2d predicted = map.evaluate(key.first, key.second);
            if (!predicted.allFinite()) {
                continue;
            }
            const double spacing_i =
                (map.evaluate(key.first + 1.0, key.second) - predicted).norm();
            const double spacing_j =
                (map.evaluate(key.first, key.second + 1.0) - predicted).norm();
            const double spacing = std::min(spacing_i, spacing_j);
            if (!(spacing > 1.0)) {
                continue;
            }
            const double tolerance = 0.45 * spacing;

            int best = -1;
            double best_distance = tolerance;
            for (int index = 0; index < static_cast<int>(points.size());
                 ++index) {
                if (used->count(index) != 0) {
                    continue;
                }
                const double distance =
                    (points[static_cast<std::size_t>(index)] - predicted).norm();
                if (distance < best_distance) {
                    best_distance = distance;
                    best = index;
                }
            }
            if (best < 0) {
                continue;
            }
            (*grid)[key] = best;
            used->insert(best);
            ++added;
        }
        if (added == 0) {
            return;
        }
        // Growing outwards dilutes the grid; once it stops being a lattice the
        // walk has latched onto noise, so keep the previous ring.
        const LatticeSpan grown = span_of(*grid);
        const double fill = static_cast<double>(grid->size()) /
                            static_cast<double>(grown.area());
        if (fill < 0.5) {
            *grid = before;
            return;
        }
    }
}

LatticeGrid best_lattice(const std::vector<Eigen::Vector2d>& points,
                         const std::vector<double>& strengths,
                         const FloatImage& smoothed) {
    if (points.size() < 6) {
        return LatticeGrid{};
    }

    // Contrast gate. Corners of one board imaged once have comparable contrast,
    // while the pattern border also produces saddle responses three to four
    // times weaker. Without this gate the walk absorbs those border points and
    // drifts off the board; with it the pool is the board.
    double peak = 0.0;
    for (const double strength : strengths) {
        peak = std::max(peak, strength);
    }
    const double gate = 0.35 * peak;

    std::vector<int> pool_source;
    std::vector<Eigen::Vector2d> pool_points;
    std::vector<double> pool_strengths;
    for (std::size_t index = 0; index < points.size(); ++index) {
        if (strengths[index] >= gate) {
            pool_source.push_back(static_cast<int>(index));
            pool_points.push_back(points[index]);
            pool_strengths.push_back(strengths[index]);
        }
    }
    if (pool_points.size() < 6) {
        pool_source.clear();
        pool_points = points;
        pool_strengths = strengths;
        for (std::size_t index = 0; index < points.size(); ++index) {
            pool_source.push_back(static_cast<int>(index));
        }
    }

    // Try seeds from the middle of the pool outwards: a seed on the board
    // border cannot produce a full block, and an off-axis board can sit far
    // from the image centre, so the pool centroid is the reference.
    Eigen::Vector2d reference = Eigen::Vector2d::Zero();
    for (const Eigen::Vector2d& point : pool_points) {
        reference += point;
    }
    reference /= static_cast<double>(pool_points.size());

    std::vector<int> order(pool_points.size());
    for (std::size_t index = 0; index < order.size(); ++index) {
        order[index] = static_cast<int>(index);
    }
    std::sort(order.begin(), order.end(), [&](int a, int b) {
        const auto slot_a = static_cast<std::size_t>(a);
        const auto slot_b = static_cast<std::size_t>(b);
        const double da = (pool_points[slot_a] - reference).squaredNorm();
        const double db = (pool_points[slot_b] - reference).squaredNorm();
        if (std::abs(da - db) > 1e-12) {
            return da < db;
        }
        return pool_strengths[slot_a] > pool_strengths[slot_b];
    });

    LatticeGrid best;
    const int attempts = std::min<int>(12, static_cast<int>(order.size()));
    for (int attempt = 0; attempt < attempts; ++attempt) {
        LatticeGrid grid;
        std::set<int> used;
        if (!seed_block(pool_points, order[static_cast<std::size_t>(attempt)],
                        &grid, &used)) {
            continue;
        }
        grow_lattice(pool_points, &grid, &used);
        prune_non_checker_corners(smoothed, pool_points, &grid);
        if (lattice_score(grid) > lattice_score(best)) {
            best = std::move(grid);
        }
        if (best.size() >= pool_points.size()) {
            break;
        }
    }

    LatticeGrid remapped;
    for (const auto& entry : best) {
        remapped[entry.first] =
            pool_source[static_cast<std::size_t>(entry.second)];
    }
    return remapped;
}

double percentile(std::vector<double> values, double q) {
    if (values.empty()) {
        return 0.0;
    }
    std::sort(values.begin(), values.end());
    const double position = q * static_cast<double>(values.size() - 1);
    const auto low = static_cast<std::size_t>(std::floor(position));
    const auto high = static_cast<std::size_t>(std::ceil(position));
    const double fraction = position - static_cast<double>(low);
    return values[low] * (1.0 - fraction) + values[high] * fraction;
}

bool to_board_index(LatticeOrientation orientation,
                    const Eigen::Vector2i& lattice,
                    const CheckerboardSpec& spec,
                    int* column,
                    int* row) {
    const int c = orientation == LatticeOrientation::kColumnAlongI
                      ? lattice.x()
                      : lattice.y();
    const int r = orientation == LatticeOrientation::kColumnAlongI
                      ? lattice.y()
                      : lattice.x();
    if (c < 0 || r < 0 || c >= spec.columns || r >= spec.rows) {
        return false;
    }
    *column = c;
    *row = r;
    return true;
}

bool to_board_index(const LatticeCorrespondence& correspondence,
                    const Eigen::Vector2i& lattice,
                    const CheckerboardSpec& spec,
                    int* column,
                    int* row) {
    if (!to_board_index(correspondence.orientation, lattice, spec, column,
                        row)) {
        return false;
    }
    // A flip is a relabelling of a full board, so the index stays in range and
    // nothing else has to be checked here.
    if (correspondence.flip == LatticeFlip::kFlipColumns ||
        correspondence.flip == LatticeFlip::kFlipBoth) {
        *column = spec.columns - 1 - *column;
    }
    if (correspondence.flip == LatticeFlip::kFlipRows ||
        correspondence.flip == LatticeFlip::kFlipBoth) {
        *row = spec.rows - 1 - *row;
    }
    return true;
}

struct Correspondence {
    Eigen::Vector3d board_m = Eigen::Vector3d::Zero();
    Eigen::Vector2d pixel = Eigen::Vector2d::Zero();
};

std::vector<Correspondence> gather_correspondences(
    const CheckerboardSpec& spec,
    const ChessboardDetection& detection,
    LatticeOrientation orientation) {
    std::vector<Correspondence> correspondences;
    std::set<int> seen;

    for (const DetectedCorner& corner : detection.corners) {
        int column = 0;
        int row = 0;
        if (!to_board_index(orientation, corner.lattice, spec, &column, &row)) {
            continue;
        }
        const int flat = row * spec.columns + column;
        if (!seen.insert(flat).second) {
            continue;
        }
        Correspondence correspondence;
        correspondence.board_m = spec.board_point(column, row);
        correspondence.pixel = corner.pixel;
        correspondences.push_back(correspondence);
    }
    return correspondences;
}

void apply_rotation_increment(const Eigen::Vector3d& increment,
                              Eigen::Matrix3d* rotation) {
    const double angle = increment.norm();
    if (angle < 1e-15) {
        return;
    }
    *rotation = Eigen::AngleAxisd(angle, increment / angle).toRotationMatrix() *
                (*rotation);
}

// Gauss-Newton on the six pose parameters against the full fisheye model. The
// Jacobian is central-differenced: six parameters, a few dozen points and a
// camera model with a Newton solve inside make an analytic derivative a
// liability, not a speedup.
void solve_pose_residuals(const FisheyeKb4Camera& camera,
                          const std::vector<Eigen::Vector3d>& board_points,
                          const std::vector<Eigen::Vector2d>& observed,
                          Eigen::Matrix3d* rotation,
                          Eigen::Vector3d* translation,
                          int max_iterations) {
    constexpr double kEpsilon = 1e-6;
    double previous_cost = std::numeric_limits<double>::infinity();

    for (int iteration = 0; iteration < max_iterations; ++iteration) {
        Eigen::Matrix<double, 6, 6> normal = Eigen::Matrix<double, 6, 6>::Zero();
        Eigen::Matrix<double, 6, 1> gradient =
            Eigen::Matrix<double, 6, 1>::Zero();
        double cost = 0.0;

        for (std::size_t index = 0; index < board_points.size(); ++index) {
            Eigen::Vector2d predicted;
            if (!camera.project((*rotation) * board_points[index] + (*translation),
                                &predicted)) {
                continue;
            }
            const Eigen::Vector2d residual = predicted - observed[index];
            cost += residual.squaredNorm();

            Eigen::Matrix<double, 2, 6> jacobian;
            for (int k = 0; k < 6; ++k) {
                Eigen::Matrix3d rotation_plus = *rotation;
                Eigen::Matrix3d rotation_minus = *rotation;
                Eigen::Vector3d translation_plus = *translation;
                Eigen::Vector3d translation_minus = *translation;
                if (k < 3) {
                    Eigen::Vector3d increment = Eigen::Vector3d::Zero();
                    increment[k] = kEpsilon;
                    apply_rotation_increment(increment, &rotation_plus);
                    apply_rotation_increment(-increment, &rotation_minus);
                } else {
                    translation_plus[k - 3] += kEpsilon;
                    translation_minus[k - 3] -= kEpsilon;
                }
                Eigen::Vector2d plus;
                Eigen::Vector2d minus;
                if (!camera.project(rotation_plus * board_points[index] +
                                        translation_plus,
                                    &plus) ||
                    !camera.project(rotation_minus * board_points[index] +
                                        translation_minus,
                                    &minus)) {
                    jacobian.col(k).setZero();
                    continue;
                }
                jacobian.col(k) = (plus - minus) / (2.0 * kEpsilon);
            }

            normal += jacobian.transpose() * jacobian;
            gradient += jacobian.transpose() * residual;
        }

        normal.diagonal().array() += 1e-9;
        const Eigen::Matrix<double, 6, 1> step = normal.ldlt().solve(-gradient);
        if (!step.allFinite()) {
            return;
        }
        apply_rotation_increment(step.head<3>(), rotation);
        *translation += step.tail<3>();

        if (step.norm() < 1e-10) {
            return;
        }
        if (std::isfinite(previous_cost) &&
            std::abs(previous_cost - cost) < 1e-9 * std::max(1.0, cost)) {
            return;
        }
        previous_cost = cost;
    }
}

}  // namespace

// ---------------------------------------------------------------------------
// Detection
// ---------------------------------------------------------------------------

ChessboardDetection detect_checkerboard(const GrayView& view,
                                        const CheckerboardOptions& options) {
    ChessboardDetection detection;
    if (!view.is_valid()) {
        return detection;
    }

    const FloatImage smoothed = blur(to_float(view), options.smoothing_sigma_px);
    const FloatImage response = saddle_response(smoothed);

    float peak = 0.0f;
    for (int y = 0; y < response.height; ++y) {
        for (int x = 0; x < response.width; ++x) {
            peak = std::max(peak, response.at(x, y));
        }
    }
    if (!(peak > 0.0f)) {
        return detection;
    }
    const double threshold =
        std::max(options.absolute_threshold,
                 options.relative_threshold * static_cast<double>(peak));

    struct Candidate {
        int x = 0;
        int y = 0;
        double strength = 0.0;
    };

    std::vector<Candidate> candidates;
    const int margin = std::max(1, options.border_margin_px);
    for (int y = margin; y + margin < response.height; ++y) {
        for (int x = margin; x + margin < response.width; ++x) {
            const double value = static_cast<double>(response.at(x, y));
            if (value < threshold) {
                continue;
            }
            bool is_peak = true;
            for (int dy = -1; dy <= 1 && is_peak; ++dy) {
                for (int dx = -1; dx <= 1; ++dx) {
                    if (dx == 0 && dy == 0) {
                        continue;
                    }
                    if (response.at(x + dx, y + dy) > value) {
                        is_peak = false;
                        break;
                    }
                }
            }
            if (is_peak) {
                candidates.push_back(Candidate{x, y, value});
            }
        }
    }

    std::sort(candidates.begin(), candidates.end(),
              [](const Candidate& a, const Candidate& b) {
                  return a.strength > b.strength;
              });

    const int suppression = std::max(1, options.suppression_radius_px);
    std::vector<Candidate> kept;
    kept.reserve(candidates.size());
    for (const Candidate& candidate : candidates) {
        bool too_close = false;
        for (const Candidate& other : kept) {
            if (std::abs(candidate.x - other.x) <= suppression &&
                std::abs(candidate.y - other.y) <= suppression) {
                too_close = true;
                break;
            }
        }
        if (!too_close) {
            kept.push_back(candidate);
        }
    }

    detection.candidate_count = static_cast<int>(kept.size());
    if (kept.size() < 6) {
        return detection;
    }

    const FloatImage gx = gradient_x(smoothed);
    const FloatImage gy = gradient_y(smoothed);

    std::vector<Eigen::Vector2d> refined;
    std::vector<double> strengths;
    refined.reserve(kept.size());
    strengths.reserve(kept.size());
    for (const Candidate& candidate : kept) {
        Eigen::Vector2d estimate(static_cast<double>(candidate.x),
                                 static_cast<double>(candidate.y));
        estimate = refine_subpixel(gx, gy, quadratic_vertex(response, estimate),
                                   options);
        if (!estimate.allFinite()) {
            continue;
        }
        if (estimate.x() < 1.0 || estimate.y() < 1.0 ||
            estimate.x() > view.width - 2.0 ||
            estimate.y() > view.height - 2.0) {
            continue;
        }
        refined.push_back(estimate);
        strengths.push_back(candidate.strength);
    }

    const LatticeGrid grid = best_lattice(refined, strengths, smoothed);
    if (grid.empty()) {
        return detection;
    }

    const LatticeSpan span = span_of(grid);
    const int min_i = span.min_i;
    const int min_j = span.min_j;
    detection.lattice_columns = span.max_i - span.min_i + 1;
    detection.lattice_rows = span.max_j - span.min_j + 1;

    detection.corners.reserve(grid.size());
    for (const auto& entry : grid) {
        DetectedCorner corner;
        corner.pixel = refined[static_cast<std::size_t>(entry.second)];
        corner.lattice =
            Eigen::Vector2i(entry.first.first - min_i, entry.first.second - min_j);
        corner.strength = strengths[static_cast<std::size_t>(entry.second)];
        detection.corners.push_back(corner);
    }
    std::sort(detection.corners.begin(), detection.corners.end(),
              [](const DetectedCorner& a, const DetectedCorner& b) {
                  if (a.lattice.y() != b.lattice.y()) {
                      return a.lattice.y() < b.lattice.y();
                  }
                  return a.lattice.x() < b.lattice.x();
              });
    return detection;
}

// ---------------------------------------------------------------------------
// Reprojection
// ---------------------------------------------------------------------------

ReprojectionError measure_checkerboard_reprojection(
    const FisheyeKb4Camera& camera,
    const CheckerboardSpec& spec,
    const ChessboardDetection& detection,
    const LatticeCorrespondence& correspondence,
    const Eigen::Matrix3d& board_to_camera_rotation,
    const Eigen::Vector3d& board_to_camera_translation_m) {
    ReprojectionError error;
    if (!spec.is_valid()) {
        return error;
    }

    std::set<int> seen;
    for (const DetectedCorner& corner : detection.corners) {
        int column = 0;
        int row = 0;
        if (!to_board_index(correspondence, corner.lattice, spec, &column,
                            &row)) {
            continue;
        }
        const int flat = row * spec.columns + column;
        if (!seen.insert(flat).second) {
            continue;
        }
        const Eigen::Vector3d point_camera =
            board_to_camera_rotation * spec.board_point(column, row) +
            board_to_camera_translation_m;
        Eigen::Vector2d predicted;
        if (!camera.project(point_camera, &predicted)) {
            ++error.outside_fov;
            continue;
        }
        error.residuals_px.push_back((predicted - corner.pixel).norm());
    }

    error.count = static_cast<int>(error.residuals_px.size());
    error.missing = spec.corner_count() - static_cast<int>(seen.size());
    if (error.count > 0) {
        double sum = 0.0;
        for (const double residual : error.residuals_px) {
            sum += residual * residual;
            error.max_px = std::max(error.max_px, residual);
        }
        error.rms_px = std::sqrt(sum / static_cast<double>(error.count));
        error.p95_px = percentile(error.residuals_px, 0.95);
    }
    return error;
}

ReprojectionError measure_checkerboard_reprojection(
    const FisheyeKb4Camera& camera,
    const CheckerboardSpec& spec,
    const ChessboardDetection& detection,
    LatticeOrientation orientation,
    const Eigen::Matrix3d& board_to_camera_rotation,
    const Eigen::Vector3d& board_to_camera_translation_m) {
    LatticeCorrespondence correspondence;
    correspondence.orientation = orientation;
    return measure_checkerboard_reprojection(camera, spec, detection,
                                             correspondence,
                                             board_to_camera_rotation,
                                             board_to_camera_translation_m);
}

bool covers_full_board(const ChessboardDetection& detection,
                       const CheckerboardSpec& spec) {
    if (!spec.is_valid() || detection.corners.empty()) {
        return false;
    }
    return (detection.lattice_columns == spec.columns &&
            detection.lattice_rows == spec.rows) ||
           (detection.lattice_columns == spec.rows &&
            detection.lattice_rows == spec.columns);
}

LatticeMatch match_checkerboard_lattice(const FisheyeKb4Camera& camera,
                                        const CheckerboardSpec& spec,
                                        const ChessboardDetection& detection,
                                        const Eigen::Matrix3d& rotation,
                                        const Eigen::Vector3d& translation) {
    LatticeMatch match;
    if (!spec.is_valid() || detection.corners.empty()) {
        return match;
    }

    // A flip is only meaningful when the lattice covers the whole board: on a
    // partial view it would silently shift the sub-block to another part of the
    // board and could make a wrong extrinsic look plausible.
    const bool full = covers_full_board(detection, spec);
    const LatticeFlip flips[4] = {LatticeFlip::kNone, LatticeFlip::kFlipColumns,
                                 LatticeFlip::kFlipRows, LatticeFlip::kFlipBoth};
    const int flip_count = full ? 4 : 1;
    const LatticeOrientation orientations[2] = {
        LatticeOrientation::kColumnAlongI, LatticeOrientation::kColumnAlongJ};

    bool have_best = false;
    for (const auto orientation : orientations) {
        for (int index = 0; index < flip_count; ++index) {
            LatticeCorrespondence correspondence;
            correspondence.orientation = orientation;
            correspondence.flip = flips[index];

            const ReprojectionError error = measure_checkerboard_reprojection(
                camera, spec, detection, correspondence, rotation, translation);
            ++match.hypotheses;
            if (error.count == 0) {
                continue;
            }
            const bool better =
                !have_best || error.count > match.error.count ||
                (error.count == match.error.count &&
                 error.p95_px < match.error.p95_px);
            if (better) {
                match.error = error;
                match.correspondence = correspondence;
                have_best = true;
            }
        }
    }
    return match;
}

// ---------------------------------------------------------------------------
// Pose
// ---------------------------------------------------------------------------

std::optional<CheckerboardPose> solve_checkerboard_pose(
    const FisheyeKb4Camera& camera,
    const CheckerboardSpec& spec,
    const ChessboardDetection& detection,
    LatticeOrientation orientation) {
    if (!spec.is_valid()) {
        return std::nullopt;
    }
    const std::vector<Correspondence> correspondences =
        gather_correspondences(spec, detection, orientation);
    if (correspondences.size() < 6) {
        return std::nullopt;
    }

    // Planar PnP via DLT on unprojected bearing vectors: the bearings are what
    // the KB4 inverse produces, so no distortion term enters the linear stage.
    std::vector<Eigen::Vector3d> bearings;
    std::vector<Eigen::Vector3d> board_points;
    std::vector<Eigen::Vector2d> pixels;
    bearings.reserve(correspondences.size());
    board_points.reserve(correspondences.size());
    pixels.reserve(correspondences.size());
    for (const Correspondence& correspondence : correspondences) {
        Eigen::Vector3d bearing;
        if (!camera.unproject(correspondence.pixel, &bearing)) {
            continue;
        }
        bearings.push_back(bearing.normalized());
        board_points.push_back(correspondence.board_m);
        pixels.push_back(correspondence.pixel);
    }
    if (bearings.size() < 6) {
        return std::nullopt;
    }

    const auto count = static_cast<int>(bearings.size());
    Eigen::MatrixXd design = Eigen::MatrixXd::Zero(2 * count, 8);
    Eigen::VectorXd target = Eigen::VectorXd::Zero(2 * count);
    for (int index = 0; index < count; ++index) {
        const auto slot = static_cast<std::size_t>(index);
        const double x = board_points[slot].x();
        const double y = board_points[slot].y();
        const double u = bearings[slot].x();
        const double v = bearings[slot].y();
        const double w = bearings[slot].z();

        design(2 * index, 0) = w * x;
        design(2 * index, 1) = w * y;
        design(2 * index, 2) = w;
        design(2 * index, 6) = -u * x;
        design(2 * index, 7) = -u * y;
        target(2 * index) = u;

        design(2 * index + 1, 3) = w * x;
        design(2 * index + 1, 4) = w * y;
        design(2 * index + 1, 5) = w;
        design(2 * index + 1, 6) = -v * x;
        design(2 * index + 1, 7) = -v * y;
        target(2 * index + 1) = v;
    }

    const Eigen::VectorXd solution = design.colPivHouseholderQr().solve(target);
    if (!solution.allFinite()) {
        return std::nullopt;
    }

    // The eight unknowns are the first two rows of H plus h20 and h21, because
    // h22 is pinned to one: theta = (H00 H01 H02 | H10 H11 H12 | H20 H21).
    const Eigen::Vector3d h1(solution(0), solution(3), solution(6));
    const Eigen::Vector3d h2(solution(1), solution(4), solution(7));
    const Eigen::Vector3d h3(solution(2), solution(5), 1.0);

    double scale = 0.5 * (h1.norm() + h2.norm());
    if (!(scale > 1e-12)) {
        return std::nullopt;
    }
    // H and -H project identically; pick the sign that puts the board in front.
    if ((h3 / scale).z() < 0.0) {
        scale = -scale;
    }

    Eigen::Matrix3d rotation;
    rotation.col(0) = h1 / scale;
    rotation.col(1) = h2 / scale;
    rotation.col(2) = rotation.col(0).cross(rotation.col(1));
    const Eigen::JacobiSVD<Eigen::Matrix3d> svd(
        rotation, Eigen::ComputeFullU | Eigen::ComputeFullV);
    Eigen::Matrix3d u = svd.matrixU();
    Eigen::Matrix3d v = svd.matrixV();
    rotation = u * v.transpose();
    if (rotation.determinant() < 0.0) {
        v.col(2) *= -1.0;
        rotation = u * v.transpose();
    }
    Eigen::Vector3d translation = h3 / scale;
    if (!rotation.allFinite() || !translation.allFinite()) {
        return std::nullopt;
    }

    solve_pose_residuals(camera, board_points, pixels, &rotation, &translation,
                         25);

    // One round of outlier rejection: a checkerboard image that needs more than
    // that is a duplicated detection, not a slightly wrong model.
    std::vector<double> residuals;
    residuals.reserve(board_points.size());
    for (std::size_t index = 0; index < board_points.size(); ++index) {
        Eigen::Vector2d predicted;
        if (!camera.project(rotation * board_points[index] + translation,
                            &predicted)) {
            residuals.push_back(0.0);
            continue;
        }
        residuals.push_back((predicted - pixels[index]).norm());
    }

    double sum = 0.0;
    for (const double residual : residuals) {
        sum += residual * residual;
    }
    const double rms = std::sqrt(
        sum / static_cast<double>(std::max<std::size_t>(1, residuals.size())));
    const double limit = std::max(3.0 * rms, 1.0);

    std::vector<Eigen::Vector3d> filtered_board;
    std::vector<Eigen::Vector2d> filtered_pixels;
    for (std::size_t index = 0; index < residuals.size(); ++index) {
        if (residuals[index] <= limit) {
            filtered_board.push_back(board_points[index]);
            filtered_pixels.push_back(pixels[index]);
        }
    }
    if (filtered_board.size() >= 6 &&
        filtered_board.size() < board_points.size()) {
        Eigen::Matrix3d refined_rotation = rotation;
        Eigen::Vector3d refined_translation = translation;
        solve_pose_residuals(camera, filtered_board, filtered_pixels,
                             &refined_rotation, &refined_translation, 20);
        rotation = refined_rotation;
        translation = refined_translation;
    }

    CheckerboardPose pose;
    pose.rotation = rotation;
    pose.translation_m = translation;
    pose.error = measure_checkerboard_reprojection(
        camera, spec, detection, orientation, rotation, translation);
    return pose;
}

std::optional<CheckerboardFit> fit_checkerboard(
    const FisheyeKb4Camera& camera,
    const CheckerboardSpec& spec,
    const ChessboardDetection& detection) {
    std::optional<CheckerboardPose> along_i = solve_checkerboard_pose(
        camera, spec, detection, LatticeOrientation::kColumnAlongI);
    std::optional<CheckerboardPose> along_j = solve_checkerboard_pose(
        camera, spec, detection, LatticeOrientation::kColumnAlongJ);

    if (!along_i.has_value() && !along_j.has_value()) {
        return std::nullopt;
    }

    CheckerboardFit fit;
    if (!along_i.has_value()) {
        fit.pose = *along_j;
        fit.orientation = LatticeOrientation::kColumnAlongJ;
        return fit;
    }
    if (!along_j.has_value()) {
        fit.pose = *along_i;
        fit.orientation = LatticeOrientation::kColumnAlongI;
        return fit;
    }

    // Coverage first, then error. A transposed assignment can always find a
    // square sub-block of the board and fit that perfectly, so scoring on p95
    // alone would prefer 16 corners at 0.1px over all 24 at 0.2px.
    const auto better = [](const CheckerboardPose& a, const CheckerboardPose& b) {
        if (a.error.count != b.error.count) {
            return a.error.count > b.error.count;
        }
        return a.error.p95_px < b.error.p95_px;
    };

    if (better(*along_i, *along_j)) {
        fit.pose = *along_i;
        fit.orientation = LatticeOrientation::kColumnAlongI;
        fit.runner_up_p95_px = along_j->error.p95_px;
    } else {
        fit.pose = *along_j;
        fit.orientation = LatticeOrientation::kColumnAlongJ;
        fit.runner_up_p95_px = along_i->error.p95_px;
    }
    return fit;
}

}  // namespace hand_pointer
