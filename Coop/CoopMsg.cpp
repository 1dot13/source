#include "CoopMsg.h"
#include "CoopInternal.h"

#include <windows.h>

namespace coop
{
	const char *MsgTypeName( UINT16 usType )
	{
		switch ( usType )
		{
			case COOP_MSG_HELLO:			return "HELLO";
			case COOP_MSG_WELCOME:			return "WELCOME";
			case COOP_MSG_REFUSE:			return "REFUSE";
			case COOP_MSG_PLAYER_JOINED:	return "PLAYER_JOINED";
			case COOP_MSG_PLAYER_LEFT:		return "PLAYER_LEFT";
			case COOP_MSG_CHAT:				return "CHAT";
			case COOP_MSG_SYNC_BEGIN:		return "SYNC_BEGIN";
			case COOP_MSG_SYNC_CHUNK:		return "SYNC_CHUNK";
			case COOP_MSG_SYNC_ACK:			return "SYNC_ACK";
			case COOP_MSG_SYNC_LOADED:		return "SYNC_LOADED";
			case COOP_MSG_SYNC_REQUEST:		return "SYNC_REQUEST";
			case COOP_MSG_NOTICE:			return "NOTICE";
			case COOP_MSG_CONTROL:			return "CONTROL";
			case COOP_MSG_CMD_MOVE:			return "CMD_MOVE";
			case COOP_MSG_CMD_STANCE:		return "CMD_STANCE";
			case COOP_MSG_MOVE:				return "MOVE";
			case COOP_MSG_STANCE_UNUSED:	return "STANCE (unused)";
			case COOP_MSG_TILE:				return "TILE";
			case COOP_MSG_STOP:				return "STOP";
			case COOP_MSG_SIGHT:			return "SIGHT";
			case COOP_MSG_CLOCK:			return "CLOCK";
			case COOP_MSG_POSE_UNUSED:		return "POSE (unused)";
			case COOP_MSG_SOLDIER_NEW:		return "SOLDIER_NEW";
			case COOP_MSG_SOLDIER_GONE:		return "SOLDIER_GONE";
			case COOP_MSG_NOISE:			return "NOISE";
			case COOP_MSG_SEEN_QUOTE_UNUSED:	return "SEEN_QUOTE_UNUSED";
			case COOP_MSG_CMD_TURN:			return "CMD_TURN";
			case COOP_MSG_TURN_UNUSED:		return "TURN (unused)";
			case COOP_MSG_TICK:				return "TICK";
			case COOP_MSG_VITALS_UNUSED:	return "VITALS_UNUSED";
			case COOP_MSG_ANIM:				return "ANIM";
			case COOP_MSG_DIR:				return "DIR";
			case COOP_MSG_DESYNC_CHECK:		return "DESYNC_CHECK";
			case COOP_MSG_DESYNC_REPORT:	return "DESYNC_REPORT";
			case COOP_MSG_RESYNC_SOLDIER_UNUSED:	return "RESYNC_SOLDIER_UNUSED";
			case COOP_MSG_SESSION_CLOSED:	return "SESSION_CLOSED";
			case COOP_MSG_COMBAT:			return "COMBAT";
			case COOP_MSG_CMD_RESULT:		return "CMD_RESULT";
			case COOP_MSG_CMD_END_TURN:		return "CMD_END_TURN";
			case COOP_MSG_END_TURN_VOTES:	return "END_TURN_VOTES";
			case COOP_MSG_PING:				return "PING";
			case COOP_MSG_CMD_FORT_PLAN:	return "CMD_FORT_PLAN";
			case COOP_MSG_MINIGAME:			return "MINIGAME";
			case COOP_MSG_PLACEMENT:		return "PLACEMENT";
			case COOP_MSG_CMD_PLACE:		return "CMD_PLACE";
			case COOP_MSG_CMD_SWAP:			return "CMD_SWAP";
			case COOP_MSG_FORT_PLAN:		return "FORT_PLAN";
			case COOP_MSG_CMD_SECTOR_EXIT:	return "CMD_SECTOR_EXIT";
			case COOP_MSG_EXIT_VOTE:		return "EXIT_VOTE";
			case COOP_MSG_CMD_EXIT_VOTE:	return "CMD_EXIT_VOTE";
			case COOP_MSG_BANDAGE:			return "BANDAGE";
			case COOP_MSG_CMD_BANDAGE_END:	return "CMD_BANDAGE_END";
			case COOP_MSG_ITEM_DATA:		return "ITEM_DATA";
			case COOP_MSG_STATE:			return "STATE";
			case COOP_MSG_SLOT:			return "SLOT";
			case COOP_MSG_ITEM_ADD:			return "ITEM_ADD";
			case COOP_MSG_ITEM_REMOVE:		return "ITEM_REMOVE";
			case COOP_MSG_CORPSE:			return "CORPSE";
			case COOP_MSG_CORPSE_GONE:		return "CORPSE_GONE";
			case COOP_MSG_DEATH:			return "DEATH";
			case COOP_MSG_HIT:				return "HIT";
			case COOP_MSG_MAP_MARK:			return "MAP_MARK";
			case COOP_MSG_BULLET:			return "BULLET";
			case COOP_MSG_BULLET_END:		return "BULLET_END";
			case COOP_MSG_SHOT_SOUND:		return "SHOT_SOUND";
			case COOP_MSG_WINDOW_HIT:		return "WINDOW_HIT";
			case COOP_MSG_BULLET_STEPS:		return "BULLET_STEPS";
			case COOP_MSG_CMD_ATTACK:		return "CMD_ATTACK";
			case COOP_MSG_CMD_MODES:		return "CMD_MODES";
			case COOP_MSG_CMD_SKILL:		return "CMD_SKILL";
			case COOP_MSG_CMD_MILITIA_ORDER:	return "CMD_MILITIA_ORDER";
			case COOP_MSG_CMD_INV_KEY:		return "CMD_INV_KEY";
			case COOP_MSG_QUOTE:			return "QUOTE";
			case COOP_MSG_BATTLE_SOUND:		return "BATTLE_SOUND";
			case COOP_MSG_ENV:				return "ENV";
			case COOP_MSG_SCREEN:			return "SCREEN";
			case COOP_MSG_STRAT:			return "STRAT";
			case COOP_MSG_STRAT_CHECK:		return "STRAT_CHECK";
			case COOP_MSG_STRAT_REPORT:		return "STRAT_REPORT";
			case COOP_MSG_CMD_TIME:			return "CMD_TIME";
			case COOP_MSG_CMD_PAUSE:			return "CMD_PAUSE";
			case COOP_MSG_PLAYER_STATE:		return "PLAYER_STATE";
			case COOP_MSG_SECTOR_LOADING:	return "SECTOR_LOADING";
			case COOP_MSG_CMD_ROUTE:	return "CMD_ROUTE";
			case COOP_MSG_CMD_ROUTE_CANCEL:	return "CMD_ROUTE_CANCEL";
			case COOP_MSG_CMD_ASSIGN:	return "CMD_ASSIGN";
			case COOP_MSG_CMD_SQUAD:	return "CMD_SQUAD";
			case COOP_MSG_CMD_CONTRACT:	return "CMD_CONTRACT";
			case COOP_MSG_CMD_DISMISS:	return "CMD_DISMISS";
			case COOP_MSG_CMD_SLEEP:	return "CMD_SLEEP";
			case COOP_MSG_CMD_WEBSITE:	return "CMD_WEBSITE";
			case COOP_MSG_CMD_MILITIA_MAP:	return "CMD_MILITIA_MAP";
			case COOP_MSG_MILITIA_PLOT:	return "MILITIA_PLOT";
			case COOP_MSG_CMD_TRAVEL:	return "CMD_TRAVEL";
			case COOP_MSG_SKYRIDER_LINE:	return "SKYRIDER_LINE";
			case COOP_MSG_AUTORESOLVE:	return "AUTORESOLVE";
			case COOP_MSG_CMD_MILITIA_TRAIN:	return "CMD_MILITIA_TRAIN";
			case COOP_MSG_MERC_NEW:		return "MERC_NEW";
			case COOP_MSG_CMD_HIRE:		return "CMD_HIRE";
			case COOP_MSG_CMD_EMAIL_OPENED:	return "CMD_EMAIL_OPENED";
			case COOP_MSG_CMD_MERC_ACCOUNT:	return "CMD_MERC_ACCOUNT";
			case COOP_MSG_CMD_BOBBYR_ORDER:	return "CMD_BOBBYR_ORDER";
			case COOP_MSG_CMD_INSURANCE:	return "CMD_INSURANCE";
			case COOP_MSG_CMD_FLOWERS:		return "CMD_FLOWERS";
			case COOP_MSG_CMD_AIM_CALL:		return "CMD_AIM_CALL";
			case COOP_MSG_CMD_IMP:			return "CMD_IMP";
			case COOP_MSG_WORLD_BOX:		return "WORLD_BOX";
			case COOP_MSG_WORLD_BOX_CLOSE:	return "WORLD_BOX_CLOSE";
			case COOP_MSG_MAP_MESSAGE:		return "MAP_MESSAGE";
			case COOP_MSG_WORLD_BOX_ANSWER:	return "WORLD_BOX_ANSWER";
			case COOP_MSG_CMD_RENEWAL:		return "CMD_RENEWAL";
			case COOP_MSG_ITEM_VIS:			return "ITEM_VIS";
			case COOP_MSG_DOOR:				return "DOOR";
			case COOP_MSG_MAP_CHANGE:		return "MAP_CHANGE";
			case COOP_MSG_THROW:			return "THROW";
			case COOP_MSG_THROW_END:		return "THROW_END";
			case COOP_MSG_EXPLOSION:		return "EXPLOSION";
			case COOP_MSG_SMOKE:			return "SMOKE";
			case COOP_MSG_LIGHTS:			return "LIGHTS";
			case COOP_MSG_STRUCT_STATE:	return "STRUCT_STATE";
			case COOP_MSG_CMD_PICKUP:		return "CMD_PICKUP";
			case COOP_MSG_PICKUP_MENU:		return "PICKUP_MENU";
			case COOP_MSG_CMD_PICKUP_CHOICE:	return "CMD_PICKUP_CHOICE";
			case COOP_MSG_CMD_ITEM_DROP:	return "CMD_ITEM_DROP";
			case COOP_MSG_CMD_ITEM_GIVE:	return "CMD_ITEM_GIVE";
			case COOP_MSG_CMD_THROW:		return "CMD_THROW";
			case COOP_MSG_CMD_INTERACT:		return "CMD_INTERACT";
			case COOP_MSG_DOOR_MENU:		return "DOOR_MENU";
			case COOP_MSG_CMD_DOOR:			return "CMD_DOOR";
			case COOP_MSG_CMD_CLIMB:		return "CMD_CLIMB";
			case COOP_MSG_CMD_ITEM_USE:		return "CMD_ITEM_USE";
			case COOP_MSG_CMD_ITEM_MOVE:	return "CMD_ITEM_MOVE";
			case COOP_MSG_HOLDER:			return "HOLDER";
			case COOP_MSG_UI_FREE:			return "UI_FREE";
			case COOP_MSG_ITEM_LOCATOR:		return "ITEM_LOCATOR";
			case COOP_MSG_CAMERA:			return "CAMERA";
			case COOP_MSG_CMD_HAND_ANIM:	return "CMD_HAND_ANIM";
			case COOP_MSG_CMD_CONTROL:		return "CMD_CONTROL";
			case COOP_MSG_MERC_PLACED:		return "MERC_PLACED";
			case COOP_MSG_CMD_SECTOR_VIEW:	return "CMD_SECTOR_VIEW";
			case COOP_MSG_SECTOR_LIST:		return "SECTOR_LIST";
			case COOP_MSG_CMD_SECTOR_SORT:	return "CMD_SECTOR_SORT";
			case COOP_MSG_CMD_SECTOR_FLAGS:	return "CMD_SECTOR_FLAGS";
			case COOP_MSG_CMD_SECTOR_TEMPLATE:	return "CMD_SECTOR_TEMPLATE";
			case COOP_MSG_CMD_STEAL:		return "CMD_STEAL";
			case COOP_MSG_STEAL_MENU:		return "STEAL_MENU";
			case COOP_MSG_CMD_STEAL_CHOICE:	return "CMD_STEAL_CHOICE";
			case COOP_MSG_PLAYER_BOX:		return "PLAYER_BOX";
			case COOP_MSG_CMD_BOX_ANSWER:	return "CMD_BOX_ANSWER";
			case COOP_MSG_HELI:				return "HELI";
			case COOP_MSG_VEHICLE_SEAT:		return "VEHICLE_SEAT";
			case COOP_MSG_CMD_VEHICLE:		return "CMD_VEHICLE";
			case COOP_MSG_TALK:				return "TALK";
			case COOP_MSG_CMD_TALK:			return "CMD_TALK";
			case COOP_MSG_SHOP:				return "SHOP";
			case COOP_MSG_CMD_SHOP:			return "CMD_SHOP";
			case COOP_MSG_WORLD_SOUND:		return "WORLD_SOUND";
			case COOP_MSG_CMD_ITEM_OP:		return "CMD_ITEM_OP";
			case COOP_MSG_ITEMS_REPAIR:		return "ITEMS_REPAIR";
			case COOP_MSG_MAP_FIX:			return "MAP_FIX";
			case COOP_MSG_REVEAL:			return "REVEAL";
			case COOP_MSG_MINE_FLAGS:		return "MINE_FLAGS";


			default:						return "?";
		}
	}

	CoopWriter::CoopWriter( UINT16 usType, UINT32 uiSeq )
	{
		U16( usType );
		U32( uiSeq );
		U32( GetTickCount() );
		U32( PlaybackLocalTac() );
		U32( PlaybackLocalSteps() );
	}

	void CoopWriter::U8( UINT8 ubValue )
	{
		m_data.push_back( ubValue );
	}

	void CoopWriter::U16( UINT16 usValue )
	{
		U8( (UINT8)( usValue & 0xFF ) );
		U8( (UINT8)( usValue >> 8 ) );
	}

	void CoopWriter::U32( UINT32 uiValue )
	{
		U16( (UINT16)( uiValue & 0xFFFF ) );
		U16( (UINT16)( uiValue >> 16 ) );
	}

	void CoopWriter::U64( UINT64 uiValue )
	{
		U32( (UINT32)( uiValue & 0xFFFFFFFF ) );
		U32( (UINT32)( uiValue >> 32 ) );
	}

	void CoopWriter::Str( const std::string &sValue, size_t uiMaxLength )
	{
		size_t uiLength = sValue.size() < uiMaxLength ? sValue.size() : uiMaxLength;

		U16( (UINT16)uiLength );
		m_data.insert( m_data.end(), sValue.begin(), sValue.begin() + uiLength );
	}

	void CoopWriter::Bytes( const UINT8 *pData, UINT32 uiLength )
	{
		U32( uiLength );
		m_data.insert( m_data.end(), pData, pData + uiLength );
	}

	CoopReader::CoopReader( const std::vector<UINT8> &data )
		: m_data( data ), m_uiPos( 0 ), m_fOK( TRUE ), m_usType( 0 ), m_uiSeq( 0 ), m_uiRealTime( 0 ), m_uiTacTime( 0 ),
		  m_uiSteps( 0 )
	{
		m_usType = U16();
		m_uiSeq = U32();
		m_uiRealTime = U32();
		m_uiTacTime = U32();
		m_uiSteps = U32();
	}

	BOOLEAN CoopReader::Take( size_t uiBytes, const UINT8 **ppData )
	{
		if ( !m_fOK || m_data.size() - m_uiPos < uiBytes )
		{
			m_fOK = FALSE;
			return FALSE;
		}
		*ppData = m_data.data() + m_uiPos;
		m_uiPos += uiBytes;
		return TRUE;
	}

	UINT8 CoopReader::U8()
	{
		const UINT8 *p;
		return Take( 1, &p ) ? p[0] : 0;
	}

	UINT16 CoopReader::U16()
	{
		const UINT8 *p;
		return Take( 2, &p ) ? (UINT16)( p[0] | ( p[1] << 8 ) ) : 0;
	}

	UINT32 CoopReader::U32()
	{
		UINT32 uiLow = U16();
		UINT32 uiHigh = U16();
		return m_fOK ? ( uiLow | ( uiHigh << 16 ) ) : 0;
	}

	UINT64 CoopReader::U64()
	{
		UINT64 uiLow = U32();
		UINT64 uiHigh = U32();
		return m_fOK ? ( uiLow | ( uiHigh << 32 ) ) : 0;
	}

	std::string CoopReader::Str( size_t uiMaxLength )
	{
		const UINT8	*p;
		UINT16		usLength = U16();

		if ( usLength > uiMaxLength )
			m_fOK = FALSE;
		if ( !Take( usLength, &p ) )
			return std::string();
		return std::string( (const char *)p, usLength );
	}

	const UINT8 *CoopReader::Bytes( UINT32 &uiLength, UINT32 uiMaxLength )
	{
		const UINT8	*p;

		uiLength = U32();
		if ( uiLength > uiMaxLength )
			m_fOK = FALSE;
		if ( !Take( uiLength, &p ) )
		{
			uiLength = 0;
			return NULL;
		}
		return p;
	}
}
