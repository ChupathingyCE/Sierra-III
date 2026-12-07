/* The draw box's level unit (PSP_DRAWBOX=1; psp_build.py builds it only then,
 * as pal_tags.c is: it reads a BSP's tag blocks). LEVEL (the lab's
 * briefs/d1_cut.md): one block a BSP, allocated at BSP load
 * (drawbox_level_bake, called by psp_fixups.py's FIXES_DRAWBOX where the BSP
 * is made current) and freed at unload (drawbox_level_free). Beside the old
 * level path until D1's delete: nothing draws from it yet.
 *
 * d1-bake step 2: the vertex pools. Per material, its vertices once in
 * compact_build's 16-bit form (psp_ge_compact_fit and _encode, psp_ge.c:
 * written once there, not copied), the lightmap's beside them. Still to come:
 * the chunks' index runs and records, the cluster and material matrix tables
 * and the chunks' baked GE lists.
 *
 * drawbox_poison.h comes after every other include. */

#include "cseries.h"
#include "structures/structure_bsp_definitions.h"
#include "tag_files/tag_groups.h"

#include <stdlib.h>
#include <string.h>

#include "drawbox_level.h"
#include "drawbox_poison.h"

void platform_log(char const *format, ...);
int psp_geo_external(unsigned int address);
void *psp_geo_lock(unsigned int address, unsigned int size);
unsigned int psp_geo_level_stride(void);

/* a material's vertex pool; offsets into the block, 0xffffffff: none */
struct drawbox_material
{
	float compact_origin[3];
	float uv_scale[2];
	long count;
	unsigned int base_at, lightmap_at;
};

#define DRAWBOX_NONE 0xffffffffu
#define DRAWBOX_ALIGN(n) (((n) + 15u) & ~15u)

static struct
{
	void *allocated; /* malloc's; block is it rounded up to 16 bytes (the port's malloc.h has no memalign) */
	char *block; /* one block a BSP */
	unsigned int bytes;
	struct drawbox_material *materials; /* in the block, the BSP's lightmaps' materials in order */
	long material_count;
	short bsp_index;
} level = {NULL, NULL, 0, NULL, 0, -1};

void drawbox_level_free(void)
{
	free(level.allocated);
	memset(&level, 0, sizeof(level));
	level.bsp_index = -1;
}

/* the material's pack address and whether its lightmap's vertices follow its
 * own there (as psp_environment_draw reads them: vertex_buffer + 1); 0 when
 * the material isn't the compressed kind in the pack */
static unsigned int material_address(struct structure_material const *material, int *lit)
{
	struct vertex_buffer const *base = &material->vertices, *lightmap = &material->lightmap_vertices;
	unsigned int address, lightmap_address;

	*lit = 0;
	if (base->type != _rasterizer_vertex_type_environment_compressed || !base->hardware_format || base->count <= 0)
		return 0;
	address = ((unsigned int const *)base->hardware_format)[1];
	if (!psp_geo_external(address))
		return 0;
	if (lightmap->hardware_format && lightmap->count == base->count)
	{
		lightmap_address = ((unsigned int const *)lightmap->hardware_format)[1];
		*lit = lightmap_address == address + psp_geo_level_stride() * (unsigned int)base->count;
	}
	return address;
}

#define FOR_EACH_MATERIAL(bsp, k, material) \
	for (lightmap_index = 0, k = 0; lightmap_index < (bsp)->lightmaps.count; lightmap_index++) \
		for (lightmap = TAG_BLOCK_GET_ELEMENT(&(bsp)->lightmaps, lightmap_index, struct structure_lightmap), \
			material_index = 0; material_index < lightmap->materials.count; material_index++, k++) \
			if ((material = TAG_BLOCK_GET_ELEMENT(&lightmap->materials, material_index, struct structure_material)) != NULL)

void drawbox_level_bake(struct structure_bsp *bsp, short bsp_index)
{
	struct structure_lightmap *lightmap;
	struct structure_material *material;
	long lightmap_index, material_index, k, materials = 0, pooled = 0, wide = 0, unpacked = 0, most = 0;
	unsigned int stride = psp_geo_level_stride(), bytes, at, vertex_bytes = 0;
	float *scratch = NULL;
	int lit;

	drawbox_level_free();
	if (!bsp)
		return;
	/* sizes first: the materials' records, then each pool (16-byte aligned) */
	FOR_EACH_MATERIAL(bsp, k, material)
		;
	materials = k; /* every material's record, by its place in the lightmaps' order */
	bytes = DRAWBOX_ALIGN(materials * sizeof(struct drawbox_material));
	FOR_EACH_MATERIAL(bsp, k, material)
		if (material_address(material, &lit))
		{
			bytes += DRAWBOX_ALIGN(material->vertices.count * DRAWBOX_COMPACT_BYTES) * (lit ? 2 : 1);
			if (material->vertices.count > most)
				most = material->vertices.count;
		}
	level.allocated = malloc(bytes + 15);
	level.block = level.allocated ? (char *)(((unsigned int)level.allocated + 15u) & ~15u) : NULL;
	scratch = most > 0 ? (float *)malloc(most * 2 * DRAWBOX_GE_VERTEX_BYTES) : NULL;
	if (!level.block || (most > 0 && !scratch))
	{
		platform_log("drawbox level: bsp %d: no memory for %u bytes", (int)bsp_index, bytes);
		free(scratch);
		drawbox_level_free();
		return;
	}
	level.bytes = bytes;
	level.bsp_index = bsp_index;
	level.materials = (struct drawbox_material *)level.block;
	level.material_count = materials;
	at = DRAWBOX_ALIGN(materials * sizeof(struct drawbox_material));
	FOR_EACH_MATERIAL(bsp, k, material)
	{
		struct drawbox_material *pool = &level.materials[k];
		unsigned int address = material_address(material, &lit);
		long count = material->vertices.count, i, axis;
		float low[3] = {1e30f, 1e30f, 1e30f}, high[3] = {-1e30f, -1e30f, -1e30f};
		static float const origin[3] = {0.0f, 0.0f, 0.0f};
		float *base = scratch, *lightmap_uv = scratch + count * 5;
		char const *raw;
		unsigned int uv_at = (stride - 8) / 4;

		memset(pool, 0, sizeof(*pool));
		pool->base_at = pool->lightmap_at = DRAWBOX_NONE;
		if (!address)
		{
			unpacked++;
			continue;
		}
		/* the pack's bytes: the material's rendered vertices (stride each),
		 * then its lightmap's (8 each), one block, as level_stream_get reads them */
		raw = (char const *)psp_geo_lock(address, (unsigned int)count * (stride + (lit ? 8u : 0u)));
		if (!raw)
		{
			unpacked++;
			continue;
		}
		for (i = 0; i < count; i++)
		{
			float const *vertex = (float const *)(raw + stride * i);
			float *b = base + 5 * i;

			b[0] = vertex[uv_at]; b[1] = vertex[uv_at + 1];
			b[2] = vertex[0]; b[3] = vertex[1]; b[4] = vertex[2];
			for (axis = 0; axis < 3; axis++)
			{
				if (b[2 + axis] < low[axis]) low[axis] = b[2 + axis];
				if (b[2 + axis] > high[axis]) high[axis] = b[2 + axis];
			}
			if (lit)
			{
				short const *texcoord = (short const *)(raw + stride * count + 8 * i + 4);
				float *l = lightmap_uv + 5 * i;

				l[0] = (texcoord[0] * 2.0f + 1.0f) * (1.0f / 65535.0f);
				l[1] = (texcoord[1] * 2.0f + 1.0f) * (1.0f / 65535.0f);
			}
		}
		if (!psp_ge_compact_fit(low, high, base, (int)count, pool->compact_origin, pool->uv_scale))
		{
			wide++;
			continue;
		}
		pool->count = count;
		pool->base_at = at;
		at += DRAWBOX_ALIGN(count * DRAWBOX_COMPACT_BYTES);
		if (lit)
		{
			pool->lightmap_at = at;
			at += DRAWBOX_ALIGN(count * DRAWBOX_COMPACT_BYTES);
		}
		/* world positions, origin 0: the held origin (spec section 4) is the
		 * material matrix table's, later in d1-bake */
		psp_ge_compact_encode(base, lit ? lightmap_uv : NULL, (int)count, origin, pool->compact_origin, pool->uv_scale,
			(short *)(level.block + pool->base_at), lit ? (short *)(level.block + pool->lightmap_at) : NULL);
		vertex_bytes += DRAWBOX_ALIGN(count * DRAWBOX_COMPACT_BYTES) * (lit ? 2 : 1);
		pooled++;
	}
	free(scratch);
	platform_log("drawbox level: bsp %d: %ld materials (%ld pooled, %ld too wide, %ld not in the pack), %u KB vertices, "
		"%u KB block", (int)bsp_index, materials, pooled, wide, unpacked, vertex_bytes / 1024, level.bytes / 1024);
}
