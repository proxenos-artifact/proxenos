#include "refine.hpp"

#include "rabitqlib/core/estimator.hpp"

namespace rabitq_cxl {
namespace {

// split_distance_boosting reads only these query fields, so a queued point keeps the
// centroid correction of its own cluster while the scan moves on.
struct RefineQuery {
    const float* query;
    float add;
    float kbx_sum;

    [[nodiscard]] const float* rotated_query() const { return query; }
    [[nodiscard]] float g_add() const { return add; }
    [[nodiscard]] float kbxsumq() const { return kbx_sum; }
};

}  // namespace

[[gnu::noinline]] float refine_distance(
    const RefineInput& input, ExIpFunc ip_func, std::size_t padded_dim, std::size_t ex_bits
) {
    const RefineQuery query{input.rotated_query, input.g_add, input.kbxsumq};
    return rabitqlib::split_distance_boosting(
        input.ex, ip_func, query, padded_dim, ex_bits, input.ip_x0_qr
    );
}

}  // namespace rabitq_cxl
