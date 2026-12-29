/*
 * Copyright (C) Nemirtingas
 * This file is part of the ingame overlay project
 *
 * The ingame overlay project is free software; you can redistribute it
 * and/or modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 3 of the License, or (at your option) any later version.
 *
 * The ingame overlay project is distributed in the hope that it will be
 * useful, but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * Lesser General Public License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public
 * License along with the ingame overlay project; if not, see
 * <http://www.gnu.org/licenses/>.
 */

// Creating a Direct3D 9 device without D3DCREATE_FPU_PRESERVE switches the x87 FPU of the calling thread to
// single precision, and releasing the device doesn't restore it. The library creates such a device to read the
// vtables, maybe on an application thread: it must leave the precision of that thread alone.
// https://learn.microsoft.com/en-us/windows/win32/direct3d9/d3dcreate
//
// x86 only: the x87 precision can't be changed on x64.
// Direct3D 9 has no software device: this test needs a display adapter.

#include <InGameOverlay/RendererDetector.h>

#include <Windows.h>
#include <d3d9.h>
#include <cfloat>
#include <cstdio>

using namespace InGameOverlay;

namespace
{
    unsigned int GetX87Precision()
    {
        unsigned int x87ControlWord = 0;
        __control87_2(0, 0, &x87ControlWord, nullptr);
        return x87ControlWord & _MCW_PC;
    }

    void SetX87Precision(unsigned int precision)
    {
        unsigned int x87ControlWord = 0;
        __control87_2(precision, _MCW_PC, &x87ControlWord, nullptr);
    }

    const char* PrecisionName(unsigned int precision)
    {
        switch (precision)
        {
            case _PC_24: return "24 bits";
            case _PC_53: return "53 bits";
            case _PC_64: return "64 bits";
        }
        return "unknown";
    }

    // The compiler uses SSE2 for its own computations, older games use the x87 FPU.
    double DivideWithX87(double dividend, double divisor)
    {
        double result;
        __asm
        {
            fld dividend
            fdiv divisor
            fstp result
        }
        return result;
    }

    // What the library must not do: create and release a device without D3DCREATE_FPU_PRESERVE.
    bool CreateDeviceWithoutFpuPreserve()
    {
        IDirect3D9* d3d = Direct3DCreate9(D3D_SDK_VERSION);
        if (d3d == nullptr)
            return false;

        HWND window = CreateWindowExW(0, L"STATIC", L"", WS_POPUP,
            0, 0, 64, 64, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);

        D3DPRESENT_PARAMETERS parameters{};
        parameters.Windowed = TRUE;
        parameters.BackBufferWidth = 1;
        parameters.BackBufferHeight = 1;
        parameters.BackBufferCount = 1;
        parameters.SwapEffect = D3DSWAPEFFECT_DISCARD;
        parameters.hDeviceWindow = window;

        IDirect3DDevice9* device = nullptr;
        const HRESULT result = d3d->CreateDevice(D3DADAPTER_DEFAULT, D3DDEVTYPE_HAL, nullptr,
            D3DCREATE_HARDWARE_VERTEXPROCESSING, &parameters, &device);
        if (FAILED(result))
            std::printf("CreateDevice HRESULT=0x%08lx\n", static_cast<unsigned long>(result));

        if (device != nullptr)
            device->Release();
        d3d->Release();
        DestroyWindow(window);
        return SUCCEEDED(result);
    }

    bool GetDX9Renderer()
    {
        // Fails if the library couldn't create its device.
        return GetRenderer(RendererHookType_t::DirectX9) != nullptr;
    }

    bool DetectDX9Renderer()
    {
        // Nothing is presented: the detection only creates its device and waits.
        const bool detecting = DetectRenderer(false, RendererHookType_t::DirectX9);
        StopRendererDetection();
        FreeDetector();
        return detecting;
    }

    bool RunScenario(const char* name, bool (*createDevice)(), unsigned int expectedPrecision)
    {
        SetX87Precision(_PC_53);
        const bool created = createDevice();
        const unsigned int precision = GetX87Precision();
        const double third = DivideWithX87(1.0, 3.0);
        SetX87Precision(_PC_53);

        const bool passed = created && precision == expectedPrecision;
        std::printf("%s %s: created=%d precision=%s expected=%s 1/3=%.17g\n", passed ? "PASS" : "FAIL",
            name, created, PrecisionName(precision), PrecisionName(expectedPrecision), third);
        return passed;
    }
}

int main()
{
    std::setvbuf(stdout, nullptr, _IONBF, 0);

    bool passed = RunScenario("GetRenderer", GetDX9Renderer, _PC_53);
    passed = RunScenario("DetectRenderer", DetectDX9Renderer, _PC_53) && passed;

    // Shows that this Direct3D 9 implementation changes the precision, else the other scenarios prove nothing.
    // Keep it last: just after such a device is released, Direct3DCreate9Ex may also lower the precision.
    passed = RunScenario("device without D3DCREATE_FPU_PRESERVE", CreateDeviceWithoutFpuPreserve, _PC_24) && passed;

    return passed ? 0 : 1;
}
