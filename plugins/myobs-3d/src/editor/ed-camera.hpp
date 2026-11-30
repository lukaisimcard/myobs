/* myobs 3D Studio: editor viewport camera (Blender style turntable orbit, pan, dolly, fly, ortho). */
#pragma once

#include "ed-math.hpp"

namespace ed {

struct EditorCamera {
	V3 target{0, 0, 0};
	float yaw = 35.0f;   /* degrees around +Y, 0 = eye on +Z looking -Z */
	float pitch = 25.0f; /* degrees, +90 = looking straight down */
	float dist = 8.0f;
	float fov = 50.0f; /* vertical */
	bool orthographic = false;
	float zn = 0.05f, zf = 2000.0f;

	V3 offsetDir() const
	{
		float cy = std::cos(rad(yaw)), sy = std::sin(rad(yaw));
		float cp = std::cos(rad(pitch)), sp = std::sin(rad(pitch));
		return {cp * sy, sp, cp * cy};
	}
	V3 eye() const { return target + offsetDir() * dist; }
	V3 forward() const { return -offsetDir(); }
	V3 right() const { return {std::cos(rad(yaw)), 0, -std::sin(rad(yaw))}; }
	V3 up() const { return cross(right(), forward()); }

	M4 view() const { return lookAt(eye(), forward(), up()); }
	M4 proj(float aspect) const
	{
		if (orthographic) {
			float hh = dist * std::tan(rad(fov) * 0.5f);
			return ortho(hh, aspect, -zf, zf);
		}
		return perspective(fov, aspect, zn, zf);
	}

	void orbit(float dxDeg, float dyDeg)
	{
		yaw -= dxDeg;
		pitch = std::clamp(pitch + dyDeg, -90.0f, 90.0f);
		while (yaw > 180)
			yaw -= 360;
		while (yaw < -180)
			yaw += 360;
	}
	/* pan by pixel deltas for a viewport of height h */
	void pan(float dx, float dy, float h)
	{
		float worldPerPx = 2.0f * dist * std::tan(rad(fov) * 0.5f) / std::max(h, 1.0f);
		target += right() * (-dx * worldPerPx) + up() * (dy * worldPerPx);
	}
	void dolly(float factor)
	{
		dist = std::clamp(dist * factor, 0.01f, 5000.0f);
	}
	/* fly: move eye and target together; rotate around the eye */
	void flyLook(float dxDeg, float dyDeg)
	{
		V3 e = eye();
		yaw -= dxDeg;
		pitch = std::clamp(pitch + dyDeg, -89.9f, 89.9f);
		target = e - offsetDir() * dist;
	}
	void flyMove(const V3 &localDir, float amount)
	{
		V3 d = right() * localDir.x + V3(0, 1, 0) * localDir.y + forward() * localDir.z;
		target += d * amount;
	}
	/* Blender numpad views (Y up mapping: front looks along -Z) */
	void setView(float y, float p)
	{
		yaw = y;
		pitch = p;
	}
	void frame(const V3 &center, float radius)
	{
		target = center;
		float r = std::max(radius, 0.1f);
		dist = r / std::sin(rad(fov) * 0.5f) * 1.1f;
	}
	/* set from a world space camera pose (eye, forward); keeps the current distance */
	void fromPose(const V3 &e, const V3 &fwd)
	{
		V3 f = norm(fwd);
		pitch = deg(std::asin(std::clamp(-f.y, -1.0f, 1.0f)));
		yaw = deg(std::atan2(-f.x, -f.z));
		target = e + f * dist;
	}
};

} // namespace ed
