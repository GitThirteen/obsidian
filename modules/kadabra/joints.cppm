module;
#include <native/macros.h>

// =============================== //
//     KADABRA - JOINTS MODULE     //
// =============================== //

export module Obsidian.Kadabra.Joints;

import std;
import Obsidian.Magma.Vector;
import Obsidian.Magma.Matrix;
import Obsidian.Magma.Rotation;
import Obsidian.Scene.Object;

EXPORT(obsidian, kadabra)

enum class JointType
{
    Distance,
    BallSocket,
    Hinge,
    ConeTwist
};

struct Joint
{
    JointType type = JointType::BallSocket;
    std::shared_ptr<SceneObject> body_a;
    std::shared_ptr<SceneObject> body_b;

    Vector<float, 3> local_anchor_a{ 0.0f, 0.0f, 0.0f };
    Vector<float, 3> local_anchor_b{ 0.0f, 0.0f, 0.0f };
    Vector<float, 3> local_axis_a{ 0.0f, 1.0f, 0.0f };
    Vector<float, 3> local_axis_b{ 0.0f, 1.0f, 0.0f };

    // Distance joint
    float target_distance = 1.0f;

    // Hinge limits & motor (radians / rad/s)
    bool enable_limits = false;
    float min_angle = -3.14159265f;
    float max_angle =  3.14159265f;
    bool enable_motor = false;
    float motor_speed = 0.0f;
    float max_motor_torque = 10.0f;

    // Cone-twist limits (radians)
    float swing_limit = 0.78539816f; // 45 deg
    float twist_limit = 0.52359878f; // 30 deg

    // Compliance (0 = rigid, > 0 = soft spring-like XPBD compliance)
    float compliance = 0.0f;
    bool collide_connected = false;
};

namespace detail
{
    auto apply_angular_impulse(
        SceneObject& a, SceneObject& b,
        const Matrix3x3& inv_ia, const Matrix3x3& inv_ib,
        const Vector<float, 3>& ang_impulse
    ) -> void
    {
        if (a.physics().is_dynamic())
        {
            a.physics().angular_velocity -= inv_ia * ang_impulse;
        }
        if (b.physics().is_dynamic())
        {
            b.physics().angular_velocity += inv_ib * ang_impulse;
        }
    }

    auto solve_anchor_point_to_point(
        SceneObject& a, SceneObject& b,
        const Vector<float, 3>& ra, const Vector<float, 3>& rb,
        const Vector<float, 3>& pos_error,
        const Matrix3x3& inv_ia, const Matrix3x3& inv_ib,
        float dt, float compliance
    ) -> void
    {
        const float inv_ma = a.physics().inv_mass();
        const float inv_mb = b.physics().inv_mass();
        const float total_inv_m = inv_ma + inv_mb;
        if (total_inv_m <= 0.0f) return;

        const Vector<float, 3> va = a.physics().velocity + a.physics().angular_velocity.cross(ra);
        const Vector<float, 3> vb = b.physics().velocity + b.physics().angular_velocity.cross(rb);
        const Vector<float, 3> rel_v = vb - va;

        // Baumgarte bias
        constexpr float beta = 0.25f;
        const Vector<float, 3> bias = pos_error * (beta / std::max(dt, 1e-5f));
        const Vector<float, 3> rhs = -(rel_v + bias);

        // Solve along each world axis sequentially (fast, unconditionally stable)
        const Vector<float, 3> axes[3] = {
            Vector<float, 3>(1.0f, 0.0f, 0.0f),
            Vector<float, 3>(0.0f, 1.0f, 0.0f),
            Vector<float, 3>(0.0f, 0.0f, 1.0f)
        };
        const float alpha = compliance / std::max(dt * dt, 1e-8f);
        for (const auto& axis : axes)
        {
            const Vector<float, 3> ra_x_n = ra.cross(axis);
            const Vector<float, 3> rb_x_n = rb.cross(axis);
            const float k = total_inv_m
                + ra_x_n.dot(inv_ia * ra_x_n)
                + rb_x_n.dot(inv_ib * rb_x_n)
                + alpha;
            if (k <= 1e-8f) continue;

            const float lambda = rhs.dot(axis) / k;
            const Vector<float, 3> impulse = axis * lambda;
            if (inv_ma > 0.0f)
            {
                a.physics().velocity -= impulse * inv_ma;
                a.physics().angular_velocity -= inv_ia * ra.cross(impulse);
            }
            if (inv_mb > 0.0f)
            {
                b.physics().velocity += impulse * inv_mb;
                b.physics().angular_velocity += inv_ib * rb.cross(impulse);
            }
        }
    }

    auto solve_angular_axis_alignment(
        SceneObject& a, SceneObject& b,
        const Vector<float, 3>& axis_a_world, const Vector<float, 3>& axis_b_world,
        const Matrix3x3& inv_ia, const Matrix3x3& inv_ib,
        float dt
    ) -> void
    {
        const Vector<float, 3> err = axis_a_world.cross(axis_b_world);
        const float err_len = err.length();
        if (err_len <= 1e-6f) return;

        const Vector<float, 3> n = err / err_len;
        const float rel_w = (b.physics().angular_velocity - a.physics().angular_velocity).dot(n);
        const float k = n.dot(inv_ia * n) + n.dot(inv_ib * n);
        if (k <= 1e-8f) return;

        constexpr float beta = 0.25f;
        const float bias = beta * err_len / std::max(dt, 1e-5f);
        const float lambda = -(rel_w + bias) / k;
        apply_angular_impulse(a, b, inv_ia, inv_ib, n * lambda);
    }
}

auto solve_joint_velocity(const Joint& j, float dt) -> void
{
    if (!j.body_a || !j.body_b) return;
    auto& a = *j.body_a;
    auto& b = *j.body_b;

    const float inv_ma = a.physics().inv_mass();
    const float inv_mb = b.physics().inv_mass();
    if (inv_ma + inv_mb <= 0.0f) return;

    const Matrix3x3 inv_ia = a.physics().world_inv_inertia(a.transform().rotation);
    const Matrix3x3 inv_ib = b.physics().world_inv_inertia(b.transform().rotation);

    const Vector<float, 3> ra = a.transform().rotation * j.local_anchor_a;
    const Vector<float, 3> rb = b.transform().rotation * j.local_anchor_b;
    const Vector<float, 3> pa = a.transform().position + ra;
    const Vector<float, 3> pb = b.transform().position + rb;

    switch (j.type)
    {
    case JointType::Distance:
    {
        const Vector<float, 3> diff = pb - pa;
        const float dist = diff.length();
        if (dist <= 1e-6f) return;
        const Vector<float, 3> n = diff / dist;
        const float c_err = dist - j.target_distance;

        const Vector<float, 3> va = a.physics().velocity + a.physics().angular_velocity.cross(ra);
        const Vector<float, 3> vb = b.physics().velocity + b.physics().angular_velocity.cross(rb);
        const float rel_vn = (vb - va).dot(n);

        const Vector<float, 3> ra_x_n = ra.cross(n);
        const Vector<float, 3> rb_x_n = rb.cross(n);
        const float alpha = j.compliance / std::max(dt * dt, 1e-8f);
        const float k = inv_ma + inv_mb + ra_x_n.dot(inv_ia * ra_x_n) + rb_x_n.dot(inv_ib * rb_x_n) + alpha;
        if (k <= 1e-8f) return;

        constexpr float beta = 0.25f;
        const float bias = beta * c_err / std::max(dt, 1e-5f);
        const float lambda = -(rel_vn + bias) / k;
        const Vector<float, 3> impulse = n * lambda;

        if (inv_ma > 0.0f)
        {
            a.physics().velocity -= impulse * inv_ma;
            a.physics().angular_velocity -= inv_ia * ra.cross(impulse);
        }
        if (inv_mb > 0.0f)
        {
            b.physics().velocity += impulse * inv_mb;
            b.physics().angular_velocity += inv_ib * rb.cross(impulse);
        }
        break;
    }
    case JointType::BallSocket:
    {
        detail::solve_anchor_point_to_point(a, b, ra, rb, pb - pa, inv_ia, inv_ib, dt, j.compliance);
        break;
    }
    case JointType::Hinge:
    {
        // 1. Point-to-point anchor constraint
        detail::solve_anchor_point_to_point(a, b, ra, rb, pb - pa, inv_ia, inv_ib, dt, j.compliance);

        // 2. Align hinge axes
        const Vector<float, 3> ax_a = (a.transform().rotation * j.local_axis_a).normalize();
        const Vector<float, 3> ax_b = (b.transform().rotation * j.local_axis_b).normalize();
        detail::solve_angular_axis_alignment(a, b, ax_a, ax_b, inv_ia, inv_ib, dt);

        // 3. Hinge motor
        const float k_hinge = ax_a.dot(inv_ia * ax_a) + ax_a.dot(inv_ib * ax_a);
        if (j.enable_motor && k_hinge > 1e-8f)
        {
            const float rel_w = (b.physics().angular_velocity - a.physics().angular_velocity).dot(ax_a);
            float lambda = (j.motor_speed - rel_w) / k_hinge;
            const float max_imp = j.max_motor_torque * dt;
            lambda = std::clamp(lambda, -max_imp, max_imp);
            detail::apply_angular_impulse(a, b, inv_ia, inv_ib, ax_a * lambda);
        }

        // 4. Hinge angular limits
        if (j.enable_limits && k_hinge > 1e-8f)
        {
            const Quaternion q_rel = a.transform().rotation.conjugate() * b.transform().rotation;
            const Vector<float, 3> qv(q_rel.x, q_rel.y, q_rel.z);
            const float sin_half = qv.dot(j.local_axis_a.normalize());
            const float angle = 2.0f * std::atan2(sin_half, q_rel.w);

            float limit_err = 0.0f;
            if (angle < j.min_angle) limit_err = angle - j.min_angle;
            else if (angle > j.max_angle) limit_err = angle - j.max_angle;

            if (limit_err != 0.0f)
            {
                const float rel_w = (b.physics().angular_velocity - a.physics().angular_velocity).dot(ax_a);
                constexpr float beta = 0.2f;
                const float bias = beta * limit_err / std::max(dt, 1e-5f);
                const float lambda = -(rel_w + bias) / k_hinge;
                if ((limit_err > 0.0f && lambda < 0.0f) || (limit_err < 0.0f && lambda > 0.0f))
                {
                    detail::apply_angular_impulse(a, b, inv_ia, inv_ib, ax_a * lambda);
                }
            }
        }
        break;
    }
    case JointType::ConeTwist:
    {
        // 1. Point-to-point anchor constraint
        detail::solve_anchor_point_to_point(a, b, ra, rb, pb - pa, inv_ia, inv_ib, dt, j.compliance);

        // 2. Swing cone limit
        const Vector<float, 3> ax_a = (a.transform().rotation * j.local_axis_a).normalize();
        const Vector<float, 3> ax_b = (b.transform().rotation * j.local_axis_b).normalize();
        const float cos_swing = std::clamp(ax_a.dot(ax_b), -1.0f, 1.0f);
        const float swing_angle = std::acos(cos_swing);
        if (swing_angle > j.swing_limit)
        {
            const Vector<float, 3> swing_axis = ax_a.cross(ax_b);
            const float slen = swing_axis.length();
            if (slen > 1e-6f)
            {
                const Vector<float, 3> n = swing_axis / slen;
                const float k = n.dot(inv_ia * n) + n.dot(inv_ib * n);
                if (k > 1e-8f)
                {
                    const float err = swing_angle - j.swing_limit;
                    const float rel_w = (b.physics().angular_velocity - a.physics().angular_velocity).dot(n);
                    constexpr float beta = 0.2f;
                    const float lambda = -(rel_w + beta * err / std::max(dt, 1e-5f)) / k;
                    if (lambda < 0.0f)
                    {
                        detail::apply_angular_impulse(a, b, inv_ia, inv_ib, n * lambda);
                    }
                }
            }
        }

        // 3. Twist limit around primary axis
        const Quaternion q_rel = a.transform().rotation.conjugate() * b.transform().rotation;
        const Vector<float, 3> qv(q_rel.x, q_rel.y, q_rel.z);
        const float twist_sin = qv.dot(j.local_axis_a.normalize());
        const float twist_angle = 2.0f * std::atan2(twist_sin, q_rel.w);
        if (std::abs(twist_angle) > j.twist_limit)
        {
            const float k = ax_a.dot(inv_ia * ax_a) + ax_a.dot(inv_ib * ax_a);
            if (k > 1e-8f)
            {
                const float err = (twist_angle > 0.0f) ? (twist_angle - j.twist_limit) : (twist_angle + j.twist_limit);
                const float rel_w = (b.physics().angular_velocity - a.physics().angular_velocity).dot(ax_a);
                constexpr float beta = 0.2f;
                const float lambda = -(rel_w + beta * err / std::max(dt, 1e-5f)) / k;
                if ((err > 0.0f && lambda < 0.0f) || (err < 0.0f && lambda > 0.0f))
                {
                    detail::apply_angular_impulse(a, b, inv_ia, inv_ib, ax_a * lambda);
                }
            }
        }
        break;
    }
    }
}

auto solve_joint_position(const Joint& j) -> void
{
    if (!j.body_a || !j.body_b) return;
    auto& a = *j.body_a;
    auto& b = *j.body_b;

    const float inv_ma = a.physics().inv_mass();
    const float inv_mb = b.physics().inv_mass();
    const float total_inv_m = inv_ma + inv_mb;
    if (total_inv_m <= 0.0f) return;

    const Vector<float, 3> ra = a.transform().rotation * j.local_anchor_a;
    const Vector<float, 3> rb = b.transform().rotation * j.local_anchor_b;
    const Vector<float, 3> pa = a.transform().position + ra;
    const Vector<float, 3> pb = b.transform().position + rb;

    Vector<float, 3> corr(0.0f, 0.0f, 0.0f);
    if (j.type == JointType::Distance)
    {
        const Vector<float, 3> diff = pb - pa;
        const float dist = diff.length();
        if (dist > 1e-6f)
        {
            corr = (diff / dist) * (dist - j.target_distance);
        }
    }
    else
    {
        corr = pb - pa;
    }

    const float err = corr.length();
    if (err <= 1e-4f) return;

    constexpr float stiffness = 0.5f;
    const Vector<float, 3> dp = corr * (stiffness / total_inv_m);
    if (inv_ma > 0.0f) a.translate(dp * inv_ma);
    if (inv_mb > 0.0f) b.translate(-dp * inv_mb);
}

EXPORT_END
