/* The draw box's level unit (PSP_DRAWBOX=1; psp_build.py builds it only then,
 * as pal_tags.c is: it reads a BSP's tag blocks). LEVEL (the lab's
 * briefs/d1_cut.md): one block a BSP, allocated at BSP load
 * (drawbox_level_bake, called by psp_fixups.py's FIXES_DRAWBOX where the BSP
 * is made current) and freed at unload (drawbox_level_free). Beside the old
 * level path until D1's delete: nothing draws from it yet.
 *
 * d1-bake step 2: the vertex pools. Per material, its vertices once in
 * compact_build's 16-bit form (psp_ge_compact_fit and _encode, psp_ge.c:
 * written once there, not copied), the lightmap's beside them.
 * d1-bake step 3: per cluster, the surfaces its leaves reach, each once, cut
 * into (cluster, material) chunks: a 16-bit index run each (the surfaces'
 * vertex indices, into the material's pool), a 32 B chunk record with its
 * pass, and the cluster table (8 B a cluster). Still to come: the material
 * matrix table, the chunks' keys, colour and alpha test, and their baked GE
 * lists.
 *
 * drawbox_poison.h comes after every other include. */

#include "cseries.h"
#include "shaders/shader_definitions.h"
#include "shaders/shaders.h"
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

/* a chunk's pass, as structure_render_lightmaps splits a material today
 * (structure_render.c: a shader not transparent is drawn, a transparent one
 * goes to the transparent queue, with the fog offset when the material's
 * fog-plane flag is set) */
enum
{
	DRAWBOX_PASS_OPAQUE,
	DRAWBOX_PASS_FOG_PLANE,
	DRAWBOX_PASS_SEE_THROUGH,
	DRAWBOX_PASSES
};

/* a (cluster, material) chunk, 32 B (one cache half); offsets into the block.
 * base_key, lightmap_key, color, alpha_tested and the list are 0 until the
 * lists' step of d1-bake */
struct drawbox_chunk
{
	unsigned short material; /* its place in level.materials */
	unsigned char pass, alpha_tested;
	unsigned int base_key, lightmap_key, color;
	unsigned int index_at; /* the run: index_count 16-bit vertex indices into the material's pool */
	unsigned int list_at;
	unsigned short list_words, pad;
	unsigned int index_count;
};

/* a cluster's chunks, consecutive in level.chunks */
struct drawbox_cluster
{
	unsigned int first_chunk, chunk_count;
};

typedef char drawbox_chunk_size_check[sizeof(struct drawbox_chunk) == 32 ? 1 : -1];
typedef char drawbox_cluster_size_check[sizeof(struct drawbox_cluster) == 8 ? 1 : -1];

/* a leaf's surface reference as the tag holds it (8 B: surface, bsp3d node;
 * structures.c checks the size, the type isn't in a header) */
struct drawbox_surface_reference
{
	long surface_index, bsp3d_node_index;
};

#define DRAWBOX_NONE 0xffffffffu
#define DRAWBOX_ALIGN(n) (((n) + 15u) & ~15u)
#define DRAWBOX_FOG_PLANE_FLAG 2 /* structure_render.c's _structure_material_fog_plane_bit, 1 */

static struct
{
	void *allocated; /* malloc's; block is it rounded up to 16 bytes (the port's malloc.h has no memalign) */
	char *block; /* one block a BSP */
	unsigned int bytes;
	struct drawbox_material *materials; /* in the block, the BSP's lightmaps' materials in order */
	long material_count;
	short bsp_index;
	struct drawbox_cluster *clusters; /* in the block, one a BSP cluster */
	long cluster_count;
	struct drawbox_chunk *chunks; /* in the block, cluster by cluster, each cluster's by material */
	long chunk_count;
	unsigned short *indices; /* in the block, the chunks' runs in chunk order */
	unsigned int index_count;
} level = {NULL, NULL, 0, NULL, 0, -1, NULL, 0, NULL, 0, NULL, 0};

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

/* a material's pass (see DRAWBOX_PASS_OPAQUE) */
static int material_pass(struct structure_material const *material)
{
	struct shader *shader;

	if (material->shader.index == NONE)
		return DRAWBOX_PASS_OPAQUE;
	shader = shader_definition_get(material->shader.index);
	if (!shader || !shader_type_is_transparent(shader->base.type))
		return DRAWBOX_PASS_OPAQUE;
	return (material->flags & DRAWBOX_FOG_PLANE_FLAG) ? DRAWBOX_PASS_FOG_PLANE : DRAWBOX_PASS_SEE_THROUGH;
}

struct drawbox_walk
{
	long chunks, passes[DRAWBOX_PASSES];
	unsigned int indices;
};

/* the chunks, as FIXES_DRAWBYTES's census walks them (Sierra-III 80d30852):
 * per cluster, the surfaces its leaves' references reach, each once (a bit a
 * surface), then in surface order, so by material (material_of is in
 * first_surface_index order, the surfaces' runs not overlapping: the caller
 * checks), a chunk a material reached. Counts only, or with fill the cluster
 * table, the chunk records and the index runs written into the block */
static void walk_chunks(struct structure_bsp *bsp, struct structure_material *const *material_of, long materials,
	unsigned char *bits, int fill, struct drawbox_walk *walk)
{
	long cluster, surfaces = bsp->surfaces.count, bytes = surfaces / 8 + 1;
	struct structure_leaf *leaves = bsp->leaves.count > 0 ?
		TAG_BLOCK_GET_ELEMENT(&bsp->leaves, 0, struct structure_leaf) : NULL;
	struct drawbox_surface_reference *references = bsp->surface_references.count > 0 ?
		TAG_BLOCK_GET_ELEMENT(&bsp->surface_references, 0, struct drawbox_surface_reference) : NULL;
	struct structure_surface *surface_list = surfaces > 0 ?
		TAG_BLOCK_GET_ELEMENT(&bsp->surfaces, 0, struct structure_surface) : NULL;

	memset(walk, 0, sizeof(*walk));
	for (cluster = 0; cluster < bsp->clusters.count; cluster++)
	{
		long leaf_index, byte, k = 0, current = -1;
		struct drawbox_chunk *chunk = NULL;

		if (fill)
		{
			level.clusters[cluster].first_chunk = (unsigned int)walk->chunks;
			level.clusters[cluster].chunk_count = 0;
		}
		if (!leaves || !references || !surface_list)
			continue;
		memset(bits, 0, bytes);
		for (leaf_index = 0; leaf_index < bsp->leaves.count; leaf_index++)
		{
			struct structure_leaf const *leaf = &leaves[leaf_index];
			long r;

			if (leaf->cluster_index != cluster)
				continue;
			for (r = 0; r < leaf->surface_reference_count; r++)
			{
				long reference = leaf->first_surface_reference_index + r, s;

				if (reference < 0 || reference >= bsp->surface_references.count)
					continue;
				s = references[reference].surface_index;
				if (s >= 0 && s < surfaces)
					bits[s >> 3] |= (unsigned char)(1 << (s & 7));
			}
		}
		for (byte = 0; byte < bytes && k < materials; byte++)
		{
			long b;

			if (!bits[byte])
				continue;
			for (b = 0; b < 8; b++)
			{
				long s = byte * 8 + b;
				struct structure_material const *material;

				if (!(bits[byte] & (1 << b)))
					continue;
				while (k < materials && s >= material_of[k]->first_surface_index + material_of[k]->surface_count)
					k++;
				if (k == materials)
					break;
				material = material_of[k];
				if (s < material->first_surface_index)
					continue; /* in no material */
				if (k != current)
				{
					int pass = material_pass(material);

					current = k;
					if (fill)
					{
						chunk = &level.chunks[walk->chunks];
						memset(chunk, 0, sizeof(*chunk));
						chunk->material = (unsigned short)k;
						chunk->pass = (unsigned char)pass;
						chunk->index_at = (unsigned int)((char *)(level.indices + walk->indices) - level.block);
						level.clusters[cluster].chunk_count++;
					}
					walk->chunks++;
					walk->passes[pass]++;
				}
				if (fill)
				{
					unsigned short *run = level.indices + walk->indices;

					run[0] = surface_list[s].vertex_indices[0];
					run[1] = surface_list[s].vertex_indices[1];
					run[2] = surface_list[s].vertex_indices[2];
					chunk->index_count += 3;
				}
				walk->indices += 3;
			}
		}
	}
}

void drawbox_level_bake(struct structure_bsp *bsp, short bsp_index)
{
	struct structure_lightmap *lightmap;
	struct structure_material *material, **material_of = NULL;
	long lightmap_index, material_index, k, materials = 0, pooled = 0, wide = 0, unpacked = 0, most = 0, sorted = 1;
	unsigned int stride = psp_geo_level_stride(), bytes, at, vertex_bytes = 0, record_bytes;
	float *scratch = NULL;
	unsigned char *bits = NULL;
	struct drawbox_walk walk;
	int lit;

	drawbox_level_free();
	if (!bsp)
		return;
	/* sizes first: the materials' records, the cluster table, the chunks'
	 * records and index runs (a counting walk), then each pool (16-byte aligned) */
	FOR_EACH_MATERIAL(bsp, k, material)
		;
	materials = k; /* every material's record, by its place in the lightmaps' order */
	material_of = materials > 0 ? (struct structure_material **)malloc(materials * sizeof(*material_of)) : NULL;
	bits = (unsigned char *)malloc(bsp->surfaces.count / 8 + 1);
	if ((materials > 0 && !material_of) || !bits)
	{
		platform_log("drawbox level: bsp %d: no memory for the walk", (int)bsp_index);
		free(material_of);
		free(bits);
		return;
	}
	if (material_of)
		memset(material_of, 0, materials * sizeof(*material_of));
	FOR_EACH_MATERIAL(bsp, k, material)
	{
		material_of[k] = material;
		if (k > 0 && (!material_of[k - 1] ||
			material->first_surface_index < material_of[k - 1]->first_surface_index + material_of[k - 1]->surface_count))
			sorted = 0;
	}
	for (k = 0; k < materials; k++)
		if (!material_of[k])
			sorted = 0;
	if (sorted)
		walk_chunks(bsp, material_of, materials, bits, 0, &walk);
	else
		memset(&walk, 0, sizeof(walk));
	record_bytes = DRAWBOX_ALIGN(materials * sizeof(struct drawbox_material)) +
		DRAWBOX_ALIGN(bsp->clusters.count * sizeof(struct drawbox_cluster)) +
		DRAWBOX_ALIGN(walk.chunks * sizeof(struct drawbox_chunk));
	bytes = record_bytes + DRAWBOX_ALIGN(walk.indices * sizeof(unsigned short));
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
		free(material_of);
		free(bits);
		drawbox_level_free();
		return;
	}
	level.bytes = bytes;
	level.bsp_index = bsp_index;
	level.materials = (struct drawbox_material *)level.block;
	level.material_count = materials;
	at = DRAWBOX_ALIGN(materials * sizeof(struct drawbox_material));
	level.clusters = (struct drawbox_cluster *)(level.block + at);
	level.cluster_count = bsp->clusters.count;
	at += DRAWBOX_ALIGN(bsp->clusters.count * sizeof(struct drawbox_cluster));
	level.chunks = (struct drawbox_chunk *)(level.block + at);
	level.chunk_count = walk.chunks;
	at += DRAWBOX_ALIGN(walk.chunks * sizeof(struct drawbox_chunk));
	level.indices = (unsigned short *)(level.block + at);
	level.index_count = walk.indices;
	at += DRAWBOX_ALIGN(walk.indices * sizeof(unsigned short));
	if (sorted)
		walk_chunks(bsp, material_of, materials, bits, 1, &walk);
	else
		memset(level.clusters, 0, level.cluster_count * sizeof(struct drawbox_cluster));
	free(material_of);
	free(bits);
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
	platform_log("drawbox level: bsp %d: %ld clusters, %ld chunks (%ld opaque/%ld fog/%ld see-through), %ld materials "
		"(%ld pooled, %ld too wide, %ld not in the pack), %u KB vertices, %u KB indices, %u KB records, %u KB block; sorted %ld",
		(int)bsp_index, level.cluster_count, level.chunk_count, walk.passes[DRAWBOX_PASS_OPAQUE],
		walk.passes[DRAWBOX_PASS_FOG_PLANE], walk.passes[DRAWBOX_PASS_SEE_THROUGH], materials, pooled, wide, unpacked,
		vertex_bytes / 1024, level.index_count * 2 / 1024, record_bytes / 1024, level.bytes / 1024, sorted);
}
