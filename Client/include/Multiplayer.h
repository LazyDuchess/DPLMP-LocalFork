#pragma once
#include <string>
class CCharacter;
namespace Multiplayer {
void Option(const std::string &);
int StartupLevel();
void InstallHooks();
void Start();
void Update(CCharacter *, float);
void Stop();
} // namespace Multiplayer
