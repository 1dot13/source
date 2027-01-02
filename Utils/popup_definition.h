#ifndef POPUP_DEFINITION
	#define POPUP_DEFINITION

#include <memory>
#include <string>
#include <vector>

#include "sgp.h"	
#include "popup_class.h"
#include "popup_callback.h"

namespace popupGenerators{

	enum{
	dummy = 1,
	addArmor,
	addLBE,
	addWeapons,
	addWeaponGroups,
	addGrenades,
	addBombs,
	addFaceGear,
	addAmmo,
	addRifleGrenades,
	addRocketAmmo,
	addMisc,
	addKits
	};

};

class popupDefSubPopupOption;

class popupDefContent{
public:
	virtual ~popupDefContent() = default;
	virtual BOOL addToBox(POPUP * popup) = 0;
};

class popupDef{
public:
	BOOL applyToBox(POPUP* popup);

	void addOption(const std::wstring& name, UINT16 callbackId, UINT16 availId);
	void addSubPopup(std::unique_ptr<popupDefSubPopupOption> sub);
	void addGenerator(UINT16 id);

private:
	std::vector<std::unique_ptr<popupDefContent>> content;
};

class popupDefOption : public popupDefContent{
public:
	popupDefOption(const std::wstring& name, UINT16 callbackId, UINT16 availId)
		: name(name), callbackId(callbackId), availId(availId) {}

	BOOL addToBox(POPUP * popup) override;

private:
	std::wstring name;
	UINT16 callbackId;
	UINT16 availId;
};

class popupDefSubPopupOption : public popupDefContent{
public:
	BOOL addToBox(POPUP * popup) override;
	void rename(const std::wstring& newName) { name = newName; }
	popupDef& getSubDef() { return content; }

private:
	std::wstring name;
	popupDef content;
};

class popupDefContentGenerator: public popupDefContent{
public:
	explicit popupDefContentGenerator(UINT16 generatorId) : generatorId(generatorId) {}

	BOOL addToBox(POPUP * popup) override;

private:
	UINT16 generatorId;
};

#endif
