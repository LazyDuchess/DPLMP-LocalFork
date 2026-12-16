#pragma once
#include <string>
class CCharacter;
namespace Multiplayer {
void Option(const std::string &);
int StartupLevel();
bool InputBlocked();
bool IsPassenger();
void PassengerInput(bool active);
void InstallHooks();
void Start();
void CaptureViewport(void *);
void FinishRender();
void Update(CCharacter *, float);
void Stop();
} // namespace Multiplayer
