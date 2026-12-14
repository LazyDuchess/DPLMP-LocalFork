#pragma once
#include <string>
class CCharacter;
namespace Multiplayer {
void Option(const std::string &);
void Start();
void Update(CCharacter *, float);
void Stop();
} // namespace Multiplayer
