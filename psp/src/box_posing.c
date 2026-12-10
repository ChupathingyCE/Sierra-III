/* The posing box: see box_posing.h and docs/box_posing.md. */
#include "box_posing.h"

int box_posing_plan_make(struct box_posing_plan *plan, const struct box_posing_node *nodes, int count)
{
	unsigned char stack[BOX_POSING_NODES];
	int top = 0, filled = 1, k;

	if (count > BOX_POSING_NODES)
		count = BOX_POSING_NODES;
	if (count <= 0)
	{
		plan->nodes = 0;
		plan->whole = 0;
		return 0;
	}
	for (k = 0; k < BOX_POSING_NODES; k++)
		plan->parent[k] = 0;
	stack[0] = 0;
	/* the engine's order exactly: a node's matrix needs its parent's, and the
	walk reaches parents first only because it follows the tag's links */
	while (top < filled)
	{
		int at = stack[top++];
		const struct box_posing_node *node = &nodes[at];

		plan->order[top - 1] = (unsigned char)at;
		if (at != 0)
			plan->parent[at] = (unsigned char)(node->parent >= 0 && node->parent < count ? node->parent : 0);
		if (node->next_sibling >= 0 && node->next_sibling < count && filled < BOX_POSING_NODES)
			stack[filled++] = (unsigned char)node->next_sibling;
		if (node->first_child >= 0 && node->first_child < count && filled < BOX_POSING_NODES)
			stack[filled++] = (unsigned char)node->first_child;
	}
	plan->nodes = (unsigned short)filled;
	{
		/* every node once: only then may the node block's lines be claimed */
		unsigned long long seen = 0;

		plan->whole = filled == count;
		for (k = 0; k < filled && plan->whole; k++)
		{
			if (seen >> plan->order[k] & 1)
				plan->whole = 0;
			seen |= 1ull << plan->order[k];
		}
	}
	return filled;
}

#ifdef PSP_BOX_POSING
/* In the game, the engine's own product, in whichever form it takes on this
CPU (the VFPU's on the main CPU when it's on, the FPU's on the ME or with
novfpu): the box's nodes then meet the engine's markers and attachments,
which use it, in the same bits. With the box's FPU product beside the
engine's VFPU one, a held weapon's place parted in its last bits from tick 0
on the PSP (the lab's attachlog3, posenovfpu1) */
void matrix4x3_multiply(const void *a, const void *b, void *result);
#define multiply(a, b, result) matrix4x3_multiply((a), (b), (result))

/* posecat (keep word; the lab's task s2g-posecat, a probe, never for play): pose()'s
root, whole walk and partial make, timed outside their code, for the poses posetime
times (objects.c sets psp_pc_cur around psp_box_posing_pose, never on the ME); sums
over a 300-tick window: 0-1 root us, calls; 2-4 walk us, calls, nodes; 5-7 make us,
calls, nodes; 8-9 the pose call's us (posetime's), calls */
unsigned int sceKernelGetSystemTimeLow(void);
void platform_psp_log(const char *format, ...);
int psp_pc_on = -1, psp_pc_cur;
static unsigned int psp_pc_sum[10], psp_pc_window;
static __attribute__((noinline)) void psp_pc_add(int at, unsigned int t0, unsigned int nodes)
{
	psp_pc_sum[at] += sceKernelGetSystemTimeLow() - t0;
	psp_pc_sum[at + 1]++;
	if (at)
		psp_pc_sum[at + 2] += nodes;
}
void psp_pc_call(unsigned int us)
{
	psp_pc_sum[8] += us;
	psp_pc_sum[9]++;
}
static unsigned int psp_pc_mean(unsigned int sum, unsigned int t)
{
	return (sum * 10 + t / 2) / t;
}
/* psp_st_end's, t the window's ticks so far: the line at the window's end, means a
tick in tenths */
void psp_pc_tick(unsigned int t)
{
	unsigned int r[10];
	int k;

	if (t < 300)
		return;
	for (k = 0; k < 10; k++)
		r[k] = psp_pc_mean(psp_pc_sum[k], t);
	platform_psp_log("posecat: w %u ticks %u root us %u.%u calls %u.%u; walk us %u.%u calls %u.%u nodes %u.%u; "
		"make us %u.%u calls %u.%u nodes %u.%u; pose call us %u.%u calls %u.%u (a tick)", ++psp_pc_window, t,
		r[0] / 10, r[0] % 10, r[1] / 10, r[1] % 10, r[2] / 10, r[2] % 10, r[3] / 10, r[3] % 10, r[4] / 10, r[4] % 10,
		r[5] / 10, r[5] % 10, r[6] / 10, r[6] % 10, r[7] / 10, r[7] % 10, r[8] / 10, r[8] % 10, r[9] / 10, r[9] % 10);
	for (k = 0; k < 10; k++)
		psp_pc_sum[k] = 0;
}
#define PSP_PC_T0() (psp_pc_cur ? sceKernelGetSystemTimeLow() : 0u)
#define PSP_PC_ADD(at, t0, nodes) (psp_pc_cur ? psp_pc_add((at), (t0), (nodes)) : (void)0)
#else
#define PSP_PC_T0() 0u
#define PSP_PC_ADD(at, t0, nodes) ((void)(t0), (void)0)
/* result = a x b, the engine's matrix4x3_multiply term for term: b's rows
combine a's, b's position is scaled by a's scale before a's own is added.
`result` may be `b` */
static inline void multiply(const float *a, const float *b, float *result)
{
	float product[12];
	int row, column;

	for (row = 0; row < 4; row++)
		for (column = 0; column < 3; column++)
		{
			float value = b[1 + row * 3 + 0] * a[1 + column] + b[1 + row * 3 + 1] * a[1 + 3 + column] +
				b[1 + row * 3 + 2] * a[1 + 6 + column];

			if (row == 3)
				value = value * a[0] + a[1 + 9 + column];
			product[row * 3 + column] = value;
		}
	result[0] = a[0] * b[0];
	for (row = 0; row < 12; row++)
		result[1 + row] = product[row];
}
#endif

/* the engine's matrix4x3_from_orientation (matrix4x3_rotation_from_quaternion,
then the orientation's scale and translation) */
static inline void from_orientation(const float *o, float *m)
{
	float s = o[0] * o[0] + o[1] * o[1] + o[2] * o[2] + o[3] * o[3];
	float x, y, z, wx, wy, wz, xx, xy, xz, yy, yz, zz;

	s = s != 0.f ? 2.f / s : 0.f;
	x = s * o[0];
	y = s * o[1];
	z = s * o[2];
	wx = o[3] * x;
	wy = o[3] * y;
	wz = o[3] * z;
	xx = o[0] * x;
	xy = o[0] * y;
	xz = o[0] * z;
	yy = o[1] * y;
	yz = o[1] * z;
	zz = o[2] * z;
	m[0] = o[7];
	m[1] = 1.f - (yy + zz);
	m[2] = xy - wz;
	m[3] = xz + wy;
	m[4] = xy + wz;
	m[5] = 1.f - (xx + zz);
	m[6] = yz - wx;
	m[7] = xz - wy;
	m[8] = yz + wx;
	m[9] = 1.f - (xx + yy);
	m[10] = o[4];
	m[11] = o[5];
	m[12] = o[6];
}

static inline void translation(const float *p, float *m)
{
	int k;

	for (k = 0; k < 13; k++)
		m[k] = 0.f;
	m[0] = m[1] = m[5] = m[9] = 1.f;
	m[10] = p[0];
	m[11] = p[1];
	m[12] = p[2];
}

static inline void cross(const float *a, const float *b, float *out)
{
	out[0] = a[1] * b[2] - a[2] * b[1];
	out[1] = a[2] * b[0] - a[0] * b[2];
	out[2] = a[0] * b[1] - a[1] * b[0];
}

/* the root's matrix: the object's translation and rotation (with its
centre of mass and origin offset), under its parent's node if attached */
/* one object's place, by reference: the harness's records and the game's
objects both come in through it */
struct place
{
	unsigned int flags;
	const float *position, *forward, *up, *center, *origin_offset, *bounding_offset, *parent;
	float bounding_radius, scale;
};

static void root(const struct place *object, const float *node, float *out)
{
	float t[13], r[13], c[13];
	int k;

	translation(object->position, t);
	r[0] = 1.f;
	for (k = 0; k < 3; k++)
	{
		r[1 + k] = object->forward[k];
		r[7 + k] = object->up[k];
		r[10 + k] = 0.f;
	}
	cross(object->up, object->forward, r + 4);
	if (object->flags & BOX_POSE_MIRRORED)
		for (k = 4; k < 7; k++)
			r[k] = -r[k];
	if (object->flags & BOX_POSE_PHYSICS)
	{
		translation(object->center, c);
		multiply(r, c, r);
	}
	translation(object->origin_offset, c);
	multiply(r, c, r);
	if (object->flags & BOX_POSE_PARENT)
	{
		float p[13];

		/* the parent's scale and mirror are taken out of a copy: the parent's
		own block isn't ours to change */
		for (k = 0; k < 13; k++)
			p[k] = object->parent[k];
		if (p[0] != 1.f)
		{
			t[10] *= p[0];
			t[11] *= p[0];
			t[12] *= p[0];
			p[0] = 1.f;
		}
		if (object->flags & BOX_POSE_PARENT_MIRRORED)
			for (k = 4; k < 7; k++)
				p[k] = -p[k];
		multiply(p, t, out);
		multiply(out, r, out);
		multiply(out, node, out);
	}
	else
	{
		multiply(t, r, out);
		multiply(out, node, out);
	}
}

/* the node block's lines that lie wholly inside it, made ours without the
fetch a first store would cost (cache 0x18, create dirty exclusive). A
claimed line holds no defined bytes until it is stored to: the walk stores
every byte of a whole plan's block, and reads only nodes it has stored */
static void claim(box_matrix *nodes, int count)
{
#if defined(__psp__) || defined(_PSP) || defined(__mips__)
	unsigned int at = ((unsigned int)nodes + 63u) & ~63u;
	unsigned int end = ((unsigned int)nodes + (unsigned int)count * sizeof(box_matrix)) & ~63u;

	if ((unsigned int)nodes < 0x08800000u || end > 0x0A000000u)
		return;
	for (; at < end; at += 64u)
		__asm__ __volatile__("cache 0x18, 0(%0)" : : "r"(at) : "memory");
#else
	(void)nodes;
	(void)count;
#endif
}

unsigned long long box_posing_make(const struct box_posing_plan *plan, const box_orientation *orientations,
	box_matrix *nodes, unsigned long long made, unsigned long long want)
{
	unsigned long long need = want & ~made;
	int k;

	if (!need)
		return made;
	/* a node's matrix is its parent's times its own: each wanted node takes
	its parents with it, back to one made. The walk's order has every parent
	before its children, so a pass from its end carries each want up */
	for (k = plan->nodes - 1; k > 0; k--)
	{
		int at = plan->order[k];

		if (need >> at & 1)
			need |= 1ull << plan->parent[at];
	}
	need &= ~made;
	/* then in the walk's own order and with its own products, so a node made
	here is the bits the whole walk makes */
	for (k = 1; k < plan->nodes; k++)
	{
		int at = plan->order[k];

		if (need >> at & 1)
		{
			float node[13];

			from_orientation(orientations[at], node);
			multiply(nodes[plan->parent[at]], node, nodes[at]);
		}
	}
	return made | need;
}

unsigned long long box_posing_below(const struct box_posing_plan *plan, int node)
{
	unsigned long long below = 1ull << node;
	int k;

	for (k = 1; k < plan->nodes; k++)
		if (below >> plan->parent[plan->order[k]] & 1)
			below |= 1ull << plan->order[k];
	return below;
}

static unsigned long long pose(const struct box_posing_plan *plan, const struct place *object,
	const box_orientation *orientations, box_matrix *nodes, float sphere[4], int claimed, unsigned long long want)
{
	float *root_matrix = nodes[0];
	unsigned long long made = 1;
	int k;

	/* a line claimed holds nothing defined until it is stored: only a walk
	that stores every node may claim */
	if (claimed && plan->whole && plan->nodes > 1 && !(object->flags & BOX_POSE_NO_MODEL) && !~want)
		claim(nodes, plan->nodes);

	if ((object->flags & BOX_POSE_NO_MODEL) || plan->nodes == 0)
	{
		root_matrix[0] = 1.f;
		for (k = 0; k < 3; k++)
		{
			root_matrix[1 + k] = object->forward[k];
			root_matrix[7 + k] = object->up[k];
			root_matrix[10 + k] = object->position[k];
		}
		cross(object->up, object->forward, root_matrix + 4);
		made = ~0ull;
	}
	else
	{
		float node[13];

		from_orientation(orientations[0], node);
		if (object->flags & BOX_POSE_WORLD_RELATIVE)
			for (k = 0; k < 13; k++)
				root_matrix[k] = node[k];
		else
		{
			unsigned int t0 = PSP_PC_T0(); /* posecat */

			root(object, node, root_matrix);
			PSP_PC_ADD(0, t0, 0);
		}
		/* the walk: each node from its orientation, under its parent, which
		the plan's order has made already */
		if (!~want)
		{
			unsigned int t0 = PSP_PC_T0(); /* posecat: the walk's concat */

			for (k = 1; k < plan->nodes; k++)
			{
				int at = plan->order[k];

				from_orientation(orientations[at], node);
				multiply(nodes[plan->parent[at]], node, nodes[at]);
			}
			made = ~0ull;
			PSP_PC_ADD(2, t0, (unsigned int)plan->nodes - 1);
		}
		else
		{
			unsigned int t0 = PSP_PC_T0(); /* posecat: the partial walk */

			made = box_posing_make(plan, orientations, nodes, 1, want);
			PSP_PC_ADD(5, t0, made ? (unsigned int)__builtin_popcountll(made) - 1 : 0);
		}
	}
	{
		/* the engine's matrix4x3_transform_point of the bounding offset by the root */
		float x = object->bounding_offset[0], y = object->bounding_offset[1], z = object->bounding_offset[2];

		if (root_matrix[0] != 1.f)
		{
			x *= root_matrix[0];
			y *= root_matrix[0];
			z *= root_matrix[0];
		}
		for (k = 0; k < 3; k++)
			sphere[k] = root_matrix[7 + k] * z + root_matrix[4 + k] * y + root_matrix[1 + k] * x + root_matrix[10 + k];
		sphere[3] = object->scale > 0.f ? object->bounding_radius * object->scale : object->bounding_radius;
	}
	return made;
}

void box_posing_pose(const struct box_posing_plan *plan, const struct box_posing_object *object,
	const box_orientation *orientations, box_matrix *nodes, float sphere[4])
{
	struct place place;

	place.flags = object->flags;
	place.position = object->position;
	place.forward = object->forward;
	place.up = object->up;
	place.center = object->center;
	place.origin_offset = object->origin_offset;
	place.bounding_offset = object->bounding_offset;
	place.bounding_radius = object->bounding_radius;
	place.scale = object->scale;
	place.parent = object->parent;
	pose(plan, &place, orientations, nodes, sphere, 0, ~0ull);
}

unsigned long long box_posing_pose_ref(const struct box_posing_plan *plan, const struct box_posing_ref *ref,
	const box_orientation *orientations, box_matrix *nodes, float sphere[4], int claim, unsigned long long want)
{
	struct place place;

	place.flags = (ref->flags & ~(unsigned int)BOX_POSE_PHYSICS) | (ref->place->flags & BOX_POSE_PHYSICS);
	place.position = ref->position;
	place.forward = ref->forward;
	place.up = ref->up;
	place.center = ref->place->center;
	place.origin_offset = ref->place->origin_offset;
	place.bounding_offset = ref->place->bounding_offset;
	place.bounding_radius = ref->place->bounding_radius;
	place.scale = ref->scale;
	place.parent = ref->parent;
	return pose(plan, &place, orientations, nodes, sphere, claim, want);
}
