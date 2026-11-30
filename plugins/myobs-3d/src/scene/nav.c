#include "myobs3d.h"
#include "m3d-math.h"
#include <obs-interaction.h>

#define ORBIT_DEG_PER_PX 0.4f

void m3d_nav_default(struct m3d_nav *n)
{
	vec3_set(&n->target, 0.0f, 0.5f, 0.0f);
	n->distance = 8.0f;
	n->yaw = 30.0f;
	n->pitch = 20.0f;
	n->ortho = false;
	n->fov = 50.0f;
	n->znear = 0.05f;
	n->zfar = 500.0f;
}

static void nav_rot(const struct m3d_nav *n, struct quat *q)
{
	struct quat qy, qx;
	m3d_qaxis(&qy, 0, 1, 0, M3D_DEG2RAD(n->yaw));
	m3d_qaxis(&qx, 1, 0, 0, M3D_DEG2RAD(-n->pitch));
	m3d_qmul(q, &qy, &qx);
}

static void nav_axes(const struct m3d_nav *n, struct vec3 *right, struct vec3 *up, struct vec3 *fwd)
{
	struct quat q;
	struct vec3 v;
	nav_rot(n, &q);
	if (right) {
		vec3_set(&v, 1, 0, 0);
		m3d_qrot(right, &q, &v);
	}
	if (up) {
		vec3_set(&v, 0, 1, 0);
		m3d_qrot(up, &q, &v);
	}
	if (fwd) {
		vec3_set(&v, 0, 0, -1);
		m3d_qrot(fwd, &q, &v);
	}
}

void m3d_nav_eye(const struct m3d_nav *n, struct vec3 *eye)
{
	struct vec3 f;
	nav_axes(n, NULL, NULL, &f);
	vec3_mulf(&f, &f, n->distance);
	vec3_sub(eye, &n->target, &f);
}

static void clamp_nav(struct m3d_nav *n)
{
	n->pitch = m3d_clampf(n->pitch, -90.0f, 90.0f);
	n->yaw = fmodf(n->yaw, 360.0f);
	n->distance = m3d_clampf(n->distance, 0.01f, 100000.0f);
}

void m3d_nav_orbit(struct m3d_nav *n, float dx, float dy)
{
	n->yaw -= dx * ORBIT_DEG_PER_PX;
	n->pitch += dy * ORBIT_DEG_PER_PX;
	clamp_nav(n);
}

void m3d_nav_pan(struct m3d_nav *n, float dx, float dy, uint32_t vh)
{
	struct vec3 r, u;
	nav_axes(n, &r, &u, NULL);
	float k = 2.0f * n->distance * tanf(M3D_DEG2RAD(n->fov) * 0.5f) / (float)(vh ? vh : 1);
	vec3_mulf(&r, &r, -dx * k);
	vec3_mulf(&u, &u, dy * k);
	vec3_add(&n->target, &n->target, &r);
	vec3_add(&n->target, &n->target, &u);
}

void m3d_nav_zoom(struct m3d_nav *n, float steps)
{
	n->distance *= powf(0.85f, steps);
	clamp_nav(n);
}

void m3d_nav_fly_move(struct m3d_nav *n, float right, float up, float forward)
{
	struct vec3 r, u, f, d;
	nav_axes(n, &r, &u, &f);
	vec3_mulf(&r, &r, right);
	vec3_mulf(&u, &u, up);
	vec3_mulf(&f, &f, forward);
	vec3_add(&d, &r, &u);
	vec3_add(&d, &d, &f);
	vec3_add(&n->target, &n->target, &d);
}

void m3d_nav_fly_look(struct m3d_nav *n, float dx, float dy)
{
	struct vec3 eye, f;
	m3d_nav_eye(n, &eye);
	n->yaw -= dx * 0.25f;
	n->pitch -= dy * 0.25f;
	clamp_nav(n);
	nav_axes(n, NULL, NULL, &f);
	vec3_mulf(&f, &f, n->distance);
	vec3_add(&n->target, &eye, &f);
}

void m3d_nav_preset(struct m3d_nav *n, enum m3d_nav_preset p)
{
	switch (p) {
	case M3D_NAV_FRONT:
		n->yaw = 0, n->pitch = 0;
		break;
	case M3D_NAV_BACK:
		n->yaw = 180, n->pitch = 0;
		break;
	case M3D_NAV_RIGHT:
		n->yaw = 90, n->pitch = 0;
		break;
	case M3D_NAV_LEFT:
		n->yaw = -90, n->pitch = 0;
		break;
	case M3D_NAV_TOP:
		n->yaw = 0, n->pitch = 90;
		break;
	case M3D_NAV_BOTTOM:
		n->yaw = 0, n->pitch = -90;
		break;
	}
}

void m3d_nav_frame(struct m3d_nav *n, const struct vec3 *mn, const struct vec3 *mx)
{
	struct vec3 c, e;
	vec3_add(&c, mn, mx);
	vec3_mulf(&c, &c, 0.5f);
	vec3_sub(&e, mx, mn);
	float r = vec3_len(&e) * 0.5f;
	if (r < 0.05f)
		r = 0.5f;
	n->target = c;
	n->distance = r / sinf(M3D_DEG2RAD(n->fov) * 0.5f) * 1.1f;
	clamp_nav(n);
}

void m3d_nav_to_transform(const struct m3d_nav *n, struct m3d_transform *t)
{
	m3d_nav_eye(n, &t->pos);
	nav_rot(n, &t->rot);
	vec3_set(&t->scale, 1, 1, 1);
}

void m3d_nav_from_transform(struct m3d_nav *n, const struct m3d_transform *t, float focus)
{
	struct vec3 f, z;
	vec3_set(&z, 0, 0, -1);
	m3d_qrot(&f, &t->rot, &z);
	vec3_norm(&f, &f);
	n->yaw = M3D_RAD2DEG(atan2f(-f.x, -f.z));
	n->pitch = M3D_RAD2DEG(asinf(m3d_clampf(-f.y, -1.0f, 1.0f)));
	n->distance = focus > 0.01f ? focus : 5.0f;
	vec3_mulf(&f, &f, n->distance);
	vec3_add(&n->target, &t->pos, &f);
	clamp_nav(n);
}

void m3d_nav_get_view(const struct m3d_nav *n, float aspect, struct m3d_view *v)
{
	struct m3d_transform t;
	struct matrix4 w;
	m3d_nav_to_transform(n, &t);
	m3d_transform_to_matrix(&w, &t);
	struct m3d_camera_data cam;
	cam.projection = n->ortho ? M3D_PROJ_ORTHO : M3D_PROJ_PERSPECTIVE;
	cam.fov = n->fov;
	cam.ortho_size = n->distance * tanf(M3D_DEG2RAD(n->fov) * 0.5f);
	cam.znear = n->ortho ? -n->zfar * 0.5f : n->znear;
	cam.zfar = n->zfar;
	if (n->ortho) {
		/* ortho: eye placed back so nothing in front of the target is clipped */
		struct m3d_camera_data c2 = cam;
		c2.znear = 0.01f;
		struct vec3 f;
		nav_axes(n, NULL, NULL, &f);
		float back = n->zfar * 0.25f;
		w.t.x -= f.x * back;
		w.t.y -= f.y * back;
		w.t.z -= f.z * back;
		c2.zfar = n->zfar + back;
		m3d_view_from_matrix(v, &w, &c2, aspect);
		return;
	}
	m3d_view_from_matrix(v, &w, &cam, aspect);
}

/* ---- controller ---- */

enum { K_W, K_A, K_S, K_D, K_Q, K_E, K_SHIFT, K_CTRL };

void m3d_navctl_init(struct m3d_navctl *c)
{
	memset(c, 0, sizeof(*c));
	m3d_nav_default(&c->nav);
	c->fly_speed = 3.0f;
}

bool m3d_navctl_mouse_click(struct m3d_navctl *c, const struct obs_mouse_event *e, int button, bool up, uint32_t vw,
			    uint32_t vh)
{
	(void)vw;
	(void)vh;
	if (up) {
		if ((button == MOUSE_MIDDLE && c->drag >= 1 && c->drag <= 3) || (button == MOUSE_RIGHT && c->drag == 4))
			c->drag = 0;
		return false;
	}
	c->last_x = e->x;
	c->last_y = e->y;
	if (button == MOUSE_MIDDLE) {
		if (e->modifiers & INTERACT_SHIFT_KEY)
			c->drag = 2;
		else if (e->modifiers & INTERACT_CONTROL_KEY)
			c->drag = 3;
		else
			c->drag = 1;
	} else if (button == MOUSE_RIGHT) {
		c->drag = 4;
	}
	return false;
}

bool m3d_navctl_mouse_move(struct m3d_navctl *c, const struct obs_mouse_event *e, bool leave, uint32_t vw, uint32_t vh)
{
	(void)vw;
	if (leave) {
		c->drag = 0;
		return false;
	}
	/* button released outside the window: the event has no button state, so check the modifiers */
	if (c->drag >= 1 && c->drag <= 3 && !(e->modifiers & INTERACT_MOUSE_MIDDLE))
		c->drag = 0;
	if (c->drag == 4 && !(e->modifiers & INTERACT_MOUSE_RIGHT))
		c->drag = 0;
	float dx = (float)(e->x - c->last_x), dy = (float)(e->y - c->last_y);
	c->last_x = e->x;
	c->last_y = e->y;
	if (!c->drag || (dx == 0 && dy == 0))
		return false;
	switch (c->drag) {
	case 1:
		m3d_nav_orbit(&c->nav, dx, dy);
		break;
	case 2:
		m3d_nav_pan(&c->nav, dx, dy, vh);
		break;
	case 3:
		m3d_nav_zoom(&c->nav, -dy / 20.0f);
		break;
	case 4:
		m3d_nav_fly_look(&c->nav, dx, dy);
		break;
	}
	return true;
}

bool m3d_navctl_mouse_wheel(struct m3d_navctl *c, const struct obs_mouse_event *e, int x_delta, int y_delta)
{
	(void)x_delta;
	if (!y_delta)
		return false;
	float steps = (float)y_delta / 120.0f;
	if (c->drag == 4) { /* wheel while flying changes the speed */
		c->fly_speed = m3d_clampf(c->fly_speed * powf(1.25f, steps), 0.1f, 200.0f);
		return false;
	}
	if (e->modifiers & INTERACT_CONTROL_KEY)
		m3d_nav_pan(&c->nav, (float)y_delta / 4.0f, 0, 1080);
	else if (e->modifiers & INTERACT_SHIFT_KEY)
		m3d_nav_pan(&c->nav, 0, (float)y_delta / 4.0f, 1080);
	else
		m3d_nav_zoom(&c->nav, steps);
	return true;
}

bool m3d_navctl_key(struct m3d_navctl *c, const struct obs_key_event *e, bool up)
{
	uint32_t vk = e->native_vkey;
	bool ctrl = (e->modifiers & INTERACT_CONTROL_KEY) != 0;
	if (!vk && e->text && e->text[0] && !e->text[1]) {
		char ch = e->text[0];
		if (ch >= 'a' && ch <= 'z')
			ch = (char)(ch - 'a' + 'A');
		vk = (uint32_t)(unsigned char)ch;
	}
	int key = -1;
	switch (vk) {
	case 'W':
		key = K_W;
		break;
	case 'A':
		key = K_A;
		break;
	case 'S':
		key = K_S;
		break;
	case 'D':
		key = K_D;
		break;
	case 'Q':
		key = K_Q;
		break;
	case 'E':
		key = K_E;
		break;
	case 0x10: /* VK_SHIFT */
		key = K_SHIFT;
		break;
	}
	if (key >= 0) {
		c->keys[key] = !up;
		return false;
	}
	if (up)
		return false;
	switch (vk) {
	case 0x61: /* VK_NUMPAD1 */
		m3d_nav_preset(&c->nav, ctrl ? M3D_NAV_BACK : M3D_NAV_FRONT);
		return true;
	case 0x63:
		m3d_nav_preset(&c->nav, ctrl ? M3D_NAV_LEFT : M3D_NAV_RIGHT);
		return true;
	case 0x67:
		m3d_nav_preset(&c->nav, ctrl ? M3D_NAV_BOTTOM : M3D_NAV_TOP);
		return true;
	case 0x65:
		c->nav.ortho = !c->nav.ortho;
		return true;
	case 0x62:
		m3d_nav_orbit(&c->nav, 0, -15.0f / ORBIT_DEG_PER_PX);
		return true;
	case 0x68:
		m3d_nav_orbit(&c->nav, 0, 15.0f / ORBIT_DEG_PER_PX);
		return true;
	case 0x64:
		m3d_nav_orbit(&c->nav, -15.0f / ORBIT_DEG_PER_PX, 0);
		return true;
	case 0x66:
		m3d_nav_orbit(&c->nav, 15.0f / ORBIT_DEG_PER_PX, 0);
		return true;
	case 0x6B: /* VK_ADD */
		m3d_nav_zoom(&c->nav, 1);
		return true;
	case 0x6D: /* VK_SUBTRACT */
		m3d_nav_zoom(&c->nav, -1);
		return true;
	}
	return false;
}

bool m3d_navctl_tick(struct m3d_navctl *c, float seconds)
{
	if (c->drag != 4)
		return false;
	float r = (c->keys[K_D] ? 1.0f : 0.0f) - (c->keys[K_A] ? 1.0f : 0.0f);
	float f = (c->keys[K_W] ? 1.0f : 0.0f) - (c->keys[K_S] ? 1.0f : 0.0f);
	float u = (c->keys[K_E] ? 1.0f : 0.0f) - (c->keys[K_Q] ? 1.0f : 0.0f);
	if (r == 0 && f == 0 && u == 0)
		return false;
	float sp = c->fly_speed * (c->keys[K_SHIFT] ? 3.0f : 1.0f) * seconds;
	m3d_nav_fly_move(&c->nav, r * sp, u * sp, f * sp);
	return true;
}
