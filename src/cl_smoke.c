// CoD4 MP 1.7 scene, depth and smoke grenade callbacks. Validate all sites before installing any.
#include "q_shared.h"
#include "qcommon.h"
#include "client.h"
#include "cg_shared.h"
#include "r_shared.h"
#include "sys_patch.h"
#include "xassets/gfxworld.h"
#include "cl_smoke.h"
#include "v_smoke/renderer.h"

#include <math.h>
#include <stddef.h>
#include <string.h>

/* Engine data not yet named elsewhere in the client (stock 1.7 addresses). */
#define gfxRenderTargets        ((GfxRenderTarget_t*)(0xD573EB0))
#define CODE_IMAGE_FLOATZ       18

/* Stock functions the hooks chain to. */
#define ADDR_RB_DRAW_SCENE_CALL     0x64AD70
#define ADDR_RB_DRAW_SCENE          0x64ACD0
#define ADDR_RB_EMISSIVE_CALL       0x64B372
#define ADDR_RB_EMISSIVE            0x64AEF0
#define ADDR_FX_SPAWN               0x4A1150
#define ADDR_FLOATZ_REQUEST         0x5F9C1E
#define ADDR_RESET_RELEASE_CALL     0x5F5278
#define ADDR_RESET_RELEASE          0x5F3FD0

/* GfxViewInfo as far as the renderer needs it. */
typedef struct
{
	struct GfxViewParms viewParms;  /* pad[0] = zNear, pad[1] = zFar */
	struct GfxSceneDef sceneDef;
	GfxViewport sceneViewport;
} smokeViewInfo_t;

_Static_assert(sizeof(struct GfxViewParms) == 0x140, "GfxViewParms layout");
_Static_assert(offsetof(smokeViewInfo_t, sceneDef) == 0x140, "GfxViewInfo.sceneDef");
_Static_assert(offsetof(smokeViewInfo_t, sceneViewport) == 0x154, "GfxViewInfo.sceneViewport");
_Static_assert(sizeof(GfxRenderTarget_t) == 20, "GfxRenderTarget layout");

byte cl_smoke_sceneDepth;
void CL_Smoke_Stub_Composite(void);
void CL_Smoke_Stub_Particles(void);
void CL_Smoke_Stub_FxSpawn(void);
void CL_Smoke_Stub_SceneDepth(void);
void sub_5F3FD0(void);

static struct {
	qboolean hooked, featherForced;
	char map[MAX_QPATH];
	int epoch;
	char failure[96];
} smoke;
static cvar_t *cl_volumetricSmokeDepth;
static cvar_t *r_volumetricSmokeQuality;
static const char *smokeQualityNames[] = { "full", "half", "quarter", NULL };

typedef struct
{
	DWORD address;
	byte bytes[8];
	int length;
} smokeSite_t;

static qboolean CL_Smoke_CallTargets(DWORD site, DWORD target)
{
	const byte *code = (const byte*)site;
	int32_t displacement;

	if ( code[0] != 0xE8 )
	{
		return qfalse;
	}
	memcpy(&displacement, code + 1, sizeof(displacement));
	return site + 5 + displacement == target;
}

static qboolean CL_Smoke_SitesUnchanged(void)
{
	static const smokeSite_t literal[] =
	{
		{ ADDR_FX_SPAWN, { 0x83, 0xEC, 0x10, 0x53, 0x8B, 0x5C, 0x24, 0x18 }, 8 },
		{ ADDR_FLOATZ_REQUEST, { 0x88, 0x93, 0xA8, 0x13, 0x00, 0x00 }, 6 },
	};
	static const DWORD calls[][2] =
	{
		{ ADDR_RB_DRAW_SCENE_CALL, ADDR_RB_DRAW_SCENE },
		{ ADDR_RB_EMISSIVE_CALL, ADDR_RB_EMISSIVE },
		{ ADDR_RESET_RELEASE_CALL, ADDR_RESET_RELEASE },
	};
	int i;

	for ( i = 0; i < ARRAY_LEN(literal); ++i )
	{
		if ( memcmp((const void*)literal[i].address, literal[i].bytes, literal[i].length) )
		{
			Com_sprintf(smoke.failure, sizeof(smoke.failure), "hook site 0x%lx already modified", literal[i].address);
			return qfalse;
		}
	}
	for ( i = 0; i < ARRAY_LEN(calls); ++i )
	{
		if ( !CL_Smoke_CallTargets(calls[i][0], calls[i][1]) )
		{
			Com_sprintf(smoke.failure, sizeof(smoke.failure), "hook site 0x%lx already modified", calls[i][0]);
			return qfalse;
		}
	}
	return qtrue;
}

static void CL_Smoke_ReleaseForReset(void)
{
	CL_Smoke_DeviceLost();
	sub_5F3FD0();
}

void CL_Smoke_Patch(void)
{
	if ( !CL_Smoke_SitesUnchanged() )
	{
		return;
	}
	SetCall(ADDR_RB_DRAW_SCENE_CALL, CL_Smoke_Stub_Composite);
	SetCall(ADDR_RB_EMISSIVE_CALL, CL_Smoke_Stub_Particles);
	SetJump(ADDR_FX_SPAWN, CL_Smoke_Stub_FxSpawn);
	SetJump(ADDR_FLOATZ_REQUEST, CL_Smoke_Stub_SceneDepth);
	*(byte*)(ADDR_FLOATZ_REQUEST + 5) = NOP;
	SetCall(ADDR_RESET_RELEASE_CALL, CL_Smoke_ReleaseForReset);
	smoke.hooked = qtrue;
}

static int CL_Smoke_InfoValue(const char *info, const char *key, char *value, size_t valueSize)
{
	const char *cursor = info;
	size_t keyLength;
	int found = 0;

	if ( !info || !key || !value || !valueSize )
	{
		return -1;
	}
	value[0] = '\0';
	keyLength = strlen(key);
	if ( *cursor == '\\' )
	{
		++cursor;
	}
	while ( *cursor )
	{
		const char *keyEnd = strchr(cursor, '\\');
		const char *valueStart, *valueEnd;
		if ( !keyEnd )
		{
			return -1; /* key without a value */
		}
		valueStart = keyEnd + 1;
		valueEnd = strchr(valueStart, '\\');
		if ( !valueEnd )
		{
			valueEnd = valueStart + strlen(valueStart);
		}
		if ( (size_t)(keyEnd - cursor) == keyLength && !strncmp(cursor, key, keyLength) )
		{
			size_t length = (size_t)(valueEnd - valueStart);
			if ( found || length >= valueSize )
			{
				value[0] = '\0';
				return -1;
			}
			memcpy(value, valueStart, length);
			value[length] = '\0';
			found = 1;
		}
		if ( !*valueEnd )
		{
			break;
		}
		cursor = valueEnd + 1;
	}
	return found;
}

/* systeminfo first; serverinfo only when the key is absent there. */
static int CL_Smoke_ServerValue(const char *systeminfo, const char *serverinfo,
	const char *key, char *value, size_t size)
{
	int result = CL_Smoke_InfoValue(systeminfo ? systeminfo : "", key, value, size);
	if ( result == 0 ) result = CL_Smoke_InfoValue(serverinfo ? serverinfo : "", key, value, size);
	return result;
}

static void CL_Smoke_Status_f(void)
{
	char text[192];
	Smoke_Status(text, sizeof(text));
	Com_Printf(CON_CHANNEL_DONT_FILTER, "Volumetric smoke: %s\n", smoke.hooked ? text : smoke.failure);
}

void CL_Smoke_Init(void)
{
	cl_volumetricSmokeDepth = Cvar_RegisterBool("cl_volumetricSmokeDepth", qfalse, CVAR_ROM,
		"The active smoke renderer requires scene depth");
	Cvar_SetBool(cl_volumetricSmokeDepth, qfalse);
	r_volumetricSmokeQuality = Cvar_RegisterEnum("r_volumetricSmokeQuality", smokeQualityNames, 1,
		CVAR_ARCHIVE, "Volumetric smoke resolution");
	Cmd_AddCommand("volumetricsmoke_status", CL_Smoke_Status_f);
}

static void CL_Smoke_RequireDepthFeather(qboolean required)
{
	cvar_t *feather = Cvar_FindVar("r_zFeather");

	if ( !feather )
	{
		return;
	}
	if ( required && !feather->boolean )
	{
		smoke.featherForced = qtrue;
		Cvar_SetBool(feather, qtrue);
		Com_Printf(CON_CHANNEL_GFX, "^3Smoke:^7 r_zFeather enabled for volumetric smoke\n");
	}
	else if ( !required && smoke.featherForced )
	{
		smoke.featherForced = qfalse;
		Cvar_SetBool(feather, qfalse);
	}
}

void CL_Smoke_Frame(void)
{
	char policy[1024] = "";
	int epoch = cl.snap.snapFlags & SNAPFLAG_SERVERCOUNT;
	const char *map = "";
	if ( !smoke.hooked ) return;
	if ( clientUIActives.state == CA_ACTIVE && rgp.world && cl.snap.valid )
	{
		const char *system = CL_GetConfigString(CS_SYSTEMINFO);
		const char *server = CL_GetConfigString(CS_SERVERINFO);
		char type[8];
		int found = CL_Smoke_ServerValue(system, server, "smoke_type", type, sizeof(type));
		map = cgs.mapname;
		if ( found == 0 || (found == 1 && !strcmp(type, "1")) )
		{
			int value = CL_Smoke_ServerValue(system, server, "sv_volumetricSmoke", policy, sizeof(policy));
			if ( value < 0 ) policy[0] = '\0';
			else if ( found && !policy[0] ) strcpy(policy, "v1");
		}
	}
	int reset = strcmp(smoke.map, map) || smoke.epoch != epoch;
	Q_strncpyz(smoke.map, map, sizeof(smoke.map));
	smoke.epoch = epoch;
	int quality = r_volumetricSmokeQuality->integer;
	cl_smoke_sceneDepth = Smoke_Configure(policy, quality == 0 ? 1 : quality == 2 ? 4 : 2, reset);
	if ( cl_volumetricSmokeDepth->boolean != cl_smoke_sceneDepth )
		Cvar_SetBool(cl_volumetricSmokeDepth, cl_smoke_sceneDepth);
	CL_Smoke_RequireDepthFeather(cl_smoke_sceneDepth);
}

void CL_Smoke_DeviceLost(void)
{
	if ( smoke.hooked ) Smoke_DeviceLost();
}

static void CL_Smoke_Render(const smokeViewInfo_t *info, qboolean particles)
{
	if ( !cl_smoke_sceneDepth || !info || !r_dx.device ) return;
	const struct GfxViewParms *parms = &info->viewParms;
	const float *projection = (const float *)&parms->projectionMatrix;
	struct GfxImage *depth = gfxCmdBufSourceState.input.codeImages[CODE_IMAGE_FLOATZ];
	smokeView_t view = {0};
	if ( rgp.world )
	{
		const GfxLightGrid *g = &rgp.world->lightGrid;
		view.grid = (smokeGrid_t){g->rowAxis, g->colAxis, g->rawRowDataSize, g->entryCount, g->colorCount,
			g->mins, g->maxs, g->rowDataStart, g->rawRowData, (const byte*)g->entries, (const byte*)g->colors};
		AngleVectors(rgp.world->sunParse.angles, view.sun, NULL, NULL);
		if ( view.sun[2] < 0 ) VectorScale(view.sun, -1, view.sun);
	}
	view.projectionZ[0] = projection[10];
	view.projectionZ[1] = projection[14];
	VectorCopy(parms->origin, view.eye);
	memcpy(view.axis, parms->axis, sizeof(view.axis));
	view.tanX = 1.f / fabsf(projection[0]);
	view.tanY = 1.f / fabsf(projection[5]);
	view.time = info->sceneDef.time;
	view.x = info->sceneViewport.x;
	view.y = info->sceneViewport.y;
	view.width = info->sceneViewport.width;
	view.height = info->sceneViewport.height;
	Smoke_Draw(r_dx.device, gfxRenderTargets[R_RENDERTARGET_SCENE].surface.color,
		depth ? depth->texture.basemap : NULL,
		particles ? gfxRenderTargets[R_RENDERTARGET_SCENE].surface.depthStencil : NULL, &view);
}

// Draw before the emissive pass so foreground particles blend over smoke.
// Views that skip emissive rendering still composite at the end of the scene.
static const smokeViewInfo_t *smokeDrawnView;

void CL_Smoke_ParticlesBegin(const smokeViewInfo_t *info)
{
	CL_Smoke_Render(info, qtrue);
	smokeDrawnView = info;
}

void CL_Smoke_Composite(const smokeViewInfo_t *info)
{
	if ( info != smokeDrawnView ) CL_Smoke_Render(info, qfalse);
	smokeDrawnView = NULL;
}

int CL_Smoke_FxSpawn(const char *const *effect, int time, const float *origin)
{
	if ( !cl_smoke_sceneDepth || !effect || !*effect || !origin ) return 0;
	if ( Q_stricmp(*effect, "props/american_smoke_grenade_mp") ) return 0;
	return Smoke_Spawn(origin, time);
}
