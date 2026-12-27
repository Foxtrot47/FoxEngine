#pragma once
// AMD's signed FidelityFX libraries (Windows).
#include "Engine/Core/Logger.h"
#include <string>
#include <SDL3/SDL_loadso.h>
#include <api/include/ffx_api.h>

namespace SE {

// AMD's loader, which finds the effect libraries beside it. Loaded at the first use, so a
// program runs without the libraries as long as it does not use FSR.
struct FidelityFX
{
    PfnFfxCreateContext  create = nullptr;
    PfnFfxDestroyContext destroy = nullptr;
    PfnFfxConfigure      configure = nullptr;
    PfnFfxQuery          query = nullptr;
    PfnFfxDispatch       dispatch = nullptr;

    static const FidelityFX* Get()
    {
        static const FidelityFX library = Load();
        const bool complete = library.create && library.destroy && library.configure && library.query && library.dispatch;
        return complete ? &library : nullptr;
    }

private:
    static FidelityFX Load()
    {
        FidelityFX library;
        SDL_SharedObject* object = SDL_LoadObject("amd_fidelityfx_loader_vk.dll"); // kept until the process ends
        if (!object)
            return library;
        library.create    = reinterpret_cast<PfnFfxCreateContext>(SDL_LoadFunction(object, "ffxCreateContext"));
        library.destroy   = reinterpret_cast<PfnFfxDestroyContext>(SDL_LoadFunction(object, "ffxDestroyContext"));
        library.configure = reinterpret_cast<PfnFfxConfigure>(SDL_LoadFunction(object, "ffxConfigure"));
        library.query     = reinterpret_cast<PfnFfxQuery>(SDL_LoadFunction(object, "ffxQuery"));
        library.dispatch  = reinterpret_cast<PfnFfxDispatch>(SDL_LoadFunction(object, "ffxDispatch"));
        return library;
    }
};

} // namespace SE
