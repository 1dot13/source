	#include <utility>
	#include "popup_class.h"
	#include "popup_callback.h"
	#include "sgp.h"

	#include "popup_definition.h"
	#include "Interface Items.h"

	// for getting psoldier
	#include "Map Screen Interface.h"
	#include "Map Screen Interface Map.h"
	#include "Overhead.h"

//////////////////////////////////////
//	popupDef
//////////////////////////////////////

	BOOL popupDef::applyToBox(POPUP* popup){
		for (const auto& entry : content)
		{
			if (!entry->addToBox(popup)) return FALSE;
		}

		return TRUE;
	}

	void popupDef::addOption(const std::wstring& name, UINT16 callbackId, UINT16 availId){
		// TODO: check for valid callback/avail ID
		content.push_back(std::make_unique<popupDefOption>(name, callbackId, availId));
	}

	void popupDef::addSubPopup(std::unique_ptr<popupDefSubPopupOption> sub){
		// TODO: add check for max options
		content.push_back(std::move(sub));
	}

	void popupDef::addGenerator(UINT16 id){
		// TODO: check for valid generator id
		content.push_back(std::make_unique<popupDefContentGenerator>(id));
	}


//////////////////////////////////////
//	popupDefOption helpers
//////////////////////////////////////

	static BOOL setPopupDefCallback( POPUP_OPTION * opt, UINT16 callbackId ){
	
		// TODO
		opt->setAction(NULL);

		return TRUE;

	}

	static BOOL setPopupDefAvail( POPUP_OPTION * opt, UINT16 callbackId ){
	
		// TODO
		opt->setAvail(NULL);

		return TRUE;

	}

//////////////////////////////////////
//	popupDefOption
//////////////////////////////////////
	BOOL popupDefOption::addToBox(POPUP * popup){
	
		POPUP_OPTION * opt = new POPUP_OPTION();

		opt->setName( this->name );
		if (	!setPopupDefCallback(opt, this->callbackId) 
			||	!setPopupDefAvail(opt, this->availId) )
		{
			delete opt;
			return false;
		}
		
	
		return popup->addOption(*opt);
	}


//////////////////////////////////////
//	popupDefSubPopupOption
//////////////////////////////////////
	BOOL popupDefSubPopupOption::addToBox(POPUP * popup){
	
		POPUP_SUB_POPUP_OPTION * sub = new POPUP_SUB_POPUP_OPTION( this->name );

		if( !this->content.applyToBox( sub->subPopup ) ){
			delete sub;
			return false;
		}

		return popup->addSubMenuOption(sub);	
	}
	

//////////////////////////////////////
//	popupDefContentGenerator helpers
//////////////////////////////////////

	/*
	void addArmorToPocketPopup( SOLDIERTYPE *pSoldier, INT16 sPocket, POPUP* popup );
	void addLBEToPocketPopup( SOLDIERTYPE *pSoldier, INT16 sPocket, POPUP* popup );
	void addWeaponsToPocketPopup( SOLDIERTYPE *pSoldier, INT16 sPocket, POPUP* popup );
	void addWeaponGroupsToPocketPopup( SOLDIERTYPE *pSoldier, INT16 sPocket, POPUP* popup );
	void addGrenadesToPocketPopup( SOLDIERTYPE *pSoldier, INT16 sPocket, POPUP* popup );
	void addBombsToPocketPopup( SOLDIERTYPE *pSoldier, INT16 sPocket, POPUP* popup );
	void addFaceGearToPocketPopup( SOLDIERTYPE *pSoldier, INT16 sPocket, POPUP* popup );
	void addAmmoToPocketPopup( SOLDIERTYPE *pSoldier, INT16 sPocket, POPUP* popup );

	void addRifleGrenadesToPocketPopup( SOLDIERTYPE *pSoldier, INT16 sPocket, POPUP* popup );
	void addRocketAmmoToPocketPopup( SOLDIERTYPE *pSoldier, INT16 sPocket, POPUP* popup );
	void addDrugsToPocketPopup( SOLDIERTYPE *pSoldier, INT16 sPocket, POPUP* popup );
	*/

	static BOOL applyPopupContentGenerator( POPUP * popup, UINT16 generatorId ){

		SOLDIERTYPE	*pSoldier;
		GetSoldier( &pSoldier, gCharactersList[ bSelectedInfoChar ].usSolID );

		switch(generatorId){
		case popupGenerators::dummy:
			popup->addOption(L"Dummy generator", NULL);
			break;

		case popupGenerators::addArmor:
			addArmorToPocketPopup( pSoldier, gsPocketUnderCursor, popup );
			break;
		case popupGenerators::addLBE:
			addLBEToPocketPopup( pSoldier, gsPocketUnderCursor, popup );
			break;
		case popupGenerators::addWeapons:
			addWeaponsToPocketPopup( pSoldier, gsPocketUnderCursor, popup );
			break;
		case popupGenerators::addWeaponGroups:
			addWeaponGroupsToPocketPopup( pSoldier, gsPocketUnderCursor, popup );
			break;
		case popupGenerators::addGrenades:
			addGrenadesToPocketPopup( pSoldier, gsPocketUnderCursor, popup );
			break;
		case popupGenerators::addBombs:
			addBombsToPocketPopup( pSoldier, gsPocketUnderCursor, popup );
			break;
		case popupGenerators::addFaceGear:
			addFaceGearToPocketPopup( pSoldier, gsPocketUnderCursor, popup );
			break;
		case popupGenerators::addAmmo:
			addAmmoToPocketPopup( pSoldier, gsPocketUnderCursor, popup );
			break;
		case popupGenerators::addRifleGrenades:
			addRifleGrenadesToPocketPopup( pSoldier, gsPocketUnderCursor, popup );
			break;
		case popupGenerators::addRocketAmmo:
			addRocketAmmoToPocketPopup( pSoldier, gsPocketUnderCursor, popup );
			break;
		case popupGenerators::addMisc:
			addMiscToPocketPopup( pSoldier, gsPocketUnderCursor, popup );
			break;
		case popupGenerators::addKits:
			addKitsToPocketPopup( pSoldier, gsPocketUnderCursor, popup );
			break;

		default:
			return FALSE;
		}

		return TRUE;
		
	}

//////////////////////////////////////
//	popupDefContentGenerator
//////////////////////////////////////

	BOOL popupDefContentGenerator::addToBox(POPUP * popup){
	
		return applyPopupContentGenerator( popup, this->generatorId );
	
	}
	
