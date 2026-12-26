#include "CoopInternal.h"
#include "CoopLog.h"

#include <windows.h>
#include <map>
#include <string>

#include "types.h"
#include "Isometric Utils.h"
#include "jascreens.h"
#include "Map Information.h"
#include "screenids.h"
#include "Sound Control.h"
#include "worlddef.h"

// World and item sounds for every player (doors, containers, reload,
// unload, attach, transformations). The engine plays them where the host runs the action
// (HandleDoorsOpenClose, ReloadGun, AutoReload, EmptyWeaponMagazine, AttachObject*, PlaceObject's attach,
// TransformObject, the grenade mode, the equipment template), which a client never runs for the shared world: a
// client's orders run on the host. Each of those calls goes through WorldSound first: the host sends WORLD_SOUND
// (sample, base volume, tile) and plays its own as before; a client mutes its own copy (logged once per place, so a
// place a client does run shows) and plays the host's, with volume and pan from its own camera.

namespace coop
{
	static std::map<std::string, UINT32>	gMuted;		// client: local plays muted, per place

	static BOOLEAN HostSends()
	{
		return IsHost() && SessionIsConnected() && !ClientPlayerIDs().empty();
	}

	BOOLEAN WorldSound( UINT32 uiSample, INT8 bVolume, INT32 sGridNo, const char *pWhere )
	{
		if ( !IsActive() )
			return FALSE;
		if ( IsClient() )
		{
			if ( !SessionIsConnected() )
				return FALSE;
			UINT32 &uiCount = gMuted[ pWhere ];
			if ( uiCount++ == 0 )
				Log( "client: sound %u at %d (%s) not played here: the host's WORLD_SOUND plays it (first time)", uiSample,
					sGridNo, pWhere );
			return TRUE;
		}
		if ( !HostSends() )
			return FALSE;
		UINT32		uiSeq = NextSeq();
		CoopWriter	msg( COOP_MSG_WORLD_SOUND, uiSeq );
		msg.U32( uiSample );
		msg.U8( (UINT8)bVolume );
		msg.U32( (UINT32)sGridNo );
		msg.Str( pWhere, 24 );
		SendToClients( msg );
		Log( "host: seq %u WORLD_SOUND %u volume %d at %d (%s)", uiSeq, uiSample, bVolume, sGridNo, pWhere );
		return FALSE;
	}

	static const char *FileSample( UINT32 uiSample )
	{
		switch ( uiSample )
		{
			case SAMPLE_CAMERA:			return "Sounds\\camera1.wav";
			case SAMPLE_RADIO_JAM:		return "Sounds\\radioerror2.wav";
			case SAMPLE_RADIO_SCAN:		return "Sounds\\scan1.wav";
			case SAMPLE_RADIO_ERROR:	return "Sounds\\radioerror.wav";
			default:					return NULL;
		}
	}

	static void ClientApplyWorldSound( CoopReader &msg )
	{
		UINT32		uiSample = msg.U32();
		INT8		bVolume = (INT8)msg.U8();
		INT32		sGridNo = (INT32)msg.U32();
		std::string	sWhere = msg.Str( 24 );
		if ( !msg.OK() )
		{
			Log( "client: bad WORLD_SOUND from the host" );
			return;
		}
		// Positioned only in tactical with a world (the host's tile is in the same sector: everyone is on the same map);
		// elsewhere (the map screen's inventory) as the engine plays it off tactical: base volume, middle.
		BOOLEAN fPlaced = guiCurrentScreen == GAME_SCREEN && gfWorldLoaded && !TileIsOutOfBounds( sGridNo );
		const char *pFile = FileSample( uiSample );
		if ( pFile != NULL )
			PlayJA2SampleFromFile( pFile, RATE_11025, fPlaced && uiSample != SAMPLE_CAMERA ? SoundVolume( bVolume, sGridNo ) : bVolume, 1,
				fPlaced && uiSample != SAMPLE_CAMERA ? SoundDir( sGridNo ) : MIDDLEPAN );
		else if ( fPlaced )
			PlayJA2Sample( uiSample, RATE_11025, SoundVolume( bVolume, sGridNo ), 1, SoundDir( sGridNo ) );
		else
			PlayJA2Sample( uiSample, RATE_11025, bVolume, 1, MIDDLEPAN );
		Log( "client: seq %u WORLD_SOUND %u volume %d at %d (%s): played%s", msg.Seq(), uiSample, bVolume, sGridNo,
			sWhere.c_str(), fPlaced ? "" : " in the middle" );
	}

	BOOLEAN SoundsClientApply( CoopReader &msg )
	{
		if ( msg.Type() != COOP_MSG_WORLD_SOUND )
			return FALSE;
		ClientApplyWorldSound( msg );
		return TRUE;
	}

	void SoundsStop()
	{
		gMuted.clear();
	}
}
