#include "client.h"
#include "common.h"
#include "cvar.h"
#include "mathlib.h"

cvar_t ex_interp = { "ex_interp", "0.1", FCVAR_ARCHIVE | FCVAR_PRIVILEGED };

void CL_InitExtrap( void )
{
	Cvar_RegisterVariable( &ex_interp );
}

float CL_InterpolationDelay()
{
	if ( !cls.demoplayback && !cls.passive && cl.interpolation_msec > 0 )
		return cl.interpolation_msec * 0.001f;
	return ex_interp.value > 0.0f ? ex_interp.value : 0.1f;
}

void CL_UpdatePositions( cl_entity_t* ent, float time )
{
	position_history_t* ph;

	// CN build: live players are sampled on every packet; two packets can
	// carry the same msg_time. A duplicate timestamp in the ring made
	// CL_PureOrigin bail out to the latest position for a frame
	// (freeze-then-jump at snapshot rate). Overwrite the newest sample
	// in place instead of advancing the ring.
	if ( ent->ph[ent->current_position].animtime != 0.0f
		&& time <= ent->ph[ent->current_position].animtime )
	{
		ph = &ent->ph[ent->current_position];
		VectorCopy( ent->curstate.angles, ph->angles );
		VectorCopy( ent->curstate.origin, ph->origin );
		return;
	}

	ent->current_position = ( ent->current_position + 1 ) & HISTORY_MASK;

	ph = &ent->ph[ent->current_position];
	VectorCopy( ent->curstate.angles, ph->angles );
	VectorCopy( ent->curstate.origin, ph->origin );
	ph->animtime = time;
}

void CL_ResetPositions( cl_entity_t* ent )
{
	position_history_t store;

	if ( !ent )
		return;

	store = ent->ph[ent->current_position];

	ent->current_position = 1;
	Q_memset( ent->ph, 0, sizeof( ent->ph ) );
	ent->ph[1] = store;
	ent->ph[0] = store;
}

qboolean CL_FindInterpolationUpdates(
	cl_entity_t* ent, float targettime, position_history_t** ph0, position_history_t** ph1, int* ph0Index )
{
	qboolean extrapolate;
	int i, i0, i1, imod;
	float at;

	imod = ent->current_position;
	i0 = imod & HISTORY_MASK;
	i1 = ( imod - 1 ) & HISTORY_MASK;

	extrapolate = TRUE;

	if ( ent->ph[i0].animtime >= targettime )
	{
		for ( i = 1; i < HISTORY_MAX; i++ )
		{
			at = ent->ph[( imod - i ) & HISTORY_MASK].animtime;
			if ( at == 0 )
				break;

			if ( !( at >= targettime ) )
			{
				i0 = ( imod - i + 1 ) & HISTORY_MASK;
				i1 = ( imod - i ) & HISTORY_MASK;
				extrapolate = FALSE;
				break;
			}
		}
		if ( extrapolate && ent->player && !cls.demoplayback && !cls.passive )
		{
			// A newly visible player may not have a full interpolation window yet.
			i0 = i1 = ( imod - i + 1 ) & HISTORY_MASK;
			extrapolate = FALSE;
		}
	}

	if ( ph0 )
		*ph0 = &ent->ph[i0];
	if ( ph1 )
		*ph1 = &ent->ph[i1];
	if ( ph0Index )
		*ph0Index = i0;

	return extrapolate;
}

static void CL_PureOrigin( cl_entity_t* ent, float targettime, vec_t* outorigin, vec_t* outangles )
{
	position_history_t* ph0;
	position_history_t* ph1;
	vec3_t delta, origin, angles;
	float frac;

	CL_FindInterpolationUpdates( ent, targettime, &ph0, &ph1, NULL );
	if ( !ph0 || !ph1 )
		return;

	const bool livePlayer = ent->player && !cls.demoplayback && !cls.passive;
	if ( livePlayer && ( ph0->animtime == 0.0f || ph1->animtime == 0.0f || ph0->animtime <= ph1->animtime ) )
	{
		VectorCopy( ph0->animtime != 0.0f ? ph0->origin : ent->curstate.origin, outorigin );
		VectorCopy( ph0->animtime != 0.0f ? ph0->angles : ent->curstate.angles, outangles );
		return;
	}

	if ( ph0->animtime == 0 )
	{
		VectorCopy( ph1->origin, outorigin );
		VectorCopy( ph1->angles, outangles );
		return;
	}

	VectorSubtract( ph0->origin, ph1->origin, delta );

	frac = 1.0f;
	if ( ph0->animtime != ph1->animtime )
		frac = ( targettime - ph1->animtime ) / ( ph0->animtime - ph1->animtime );

	if ( frac < 0 )
		frac = 0;
	else
	{
		// CN build: restore the original GoldSrc extrapolation cap of
		// 1.2 for live players too. Clamping at 1.0 froze the model at
		// the newest sample whenever the render target briefly passed
		// it, then it jumped on the next snapshot -- the high-frequency
		// jitter seen on bots and on low-update-rate servers.
		const float maximum = 1.2f;
		if ( frac > maximum )
			frac = maximum;
	}

	VectorMA( ph1->origin, frac, delta, origin );
	InterpolateAngles( ph1->angles, ph0->angles, angles, frac );

	VectorCopy( origin, outorigin );
	VectorCopy( angles, outangles );
}

void CL_ComputePlayerOrigin( cl_entity_t* ent )
{
	if ( !ent->player || ent->index - 1 == cl.playernum )
		return;

	if ( ent->curstate.effects & EF_NOINTERP )
	{
		VectorCopy( ent->curstate.origin, ent->origin );
		VectorCopy( ent->curstate.angles, ent->angles );
		return;
	}
	CL_InterpolateEntity( ent );
}

void CL_InterpolateEntity( cl_entity_t* ent )
{
	vec3_t origin, angles;

	CL_PureOrigin( ent, static_cast<float>( cl.time - CL_InterpolationDelay() ), origin, angles );

	VectorCopy( angles, ent->angles );
	VectorCopy( origin, ent->origin );
}
