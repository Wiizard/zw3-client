#include "STDInclude.hpp"

#include "GSC.hpp"
#include "Entity.hpp"
#include "Field.hpp"
#include "Int64.hpp"
#include "IO.hpp"
#include "Pathfinding.hpp"
#include "Script.hpp"
#include "ScriptError.hpp"
#include "ScriptModelAnim.hpp"
#include "ScriptExtension.hpp"
#include "ScriptPatches.hpp"
#include "ScriptStorage.hpp"
#include "String.hpp"
#include "UserInfo.hpp"

namespace Components::GSC
{
	GSC::GSC()
	{
		Loader::Register(new Entity());
		Loader::Register(new Field());
		Loader::Register(new Int64());
		Loader::Register(new IO());
		Loader::Register(new Pathfinding());
		Loader::Register(new Script());
		Loader::Register(new ScriptError());
		Loader::Register(new ScriptExtension());
		Loader::Register(new ScriptModelAnim());
		Loader::Register(new ScriptPatches());
		Loader::Register(new ScriptStorage());
		Loader::Register(new String());
		Loader::Register(new UserInfo());
	}
}
