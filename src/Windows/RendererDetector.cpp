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

#include <random>
#include <vector>
#include <filesystem>
#include <string>
#include <mutex>
#include <cassert>

#include <InGameOverlay/RendererDetector.h>
#include "../VulkanHelpers.h"

#include <mini_detour/mini_detour.h>

#define GLAD_GL_IMPLEMENTATION
#include <glad/gl.h>

#include "../Library.h"
#include "../StringUtils.h"

#include "DX12Hook.h"
#include "DX11Hook.h"
#include "DX10Hook.h"
#include "DX9Hook.h"
#include "OpenGLHook.h"
#include "../VulkanHook.h"
#include "DXVKDetector.h"
  
#include "DirectXVTables.h"

#ifdef INGAMEOVERLAY_USE_SPDLOG

#include <spdlog/sinks/dist_sink.h>
#include <spdlog/sinks/msvc_sink.h>
#include <spdlog/sinks/stdout_color_sinks.h>

#endif

#include <Windows.h>
  
#ifdef GetModuleHandle
    #undef GetModuleHandle
#endif
#ifdef GetSystemDirectory
    #undef GetSystemDirectory
#endif

#define TRY_HOOK_FUNCTION(NAME, HOOK) do { if (!_DetectionHooks.HookFunc(std::make_pair<void**, void*>(&(void*&)NAME, (void*)HOOK))) { \
    INGAMEOVERLAY_ERROR("Failed to hook {}", #NAME); } } while(0)

namespace InGameOverlay {

static constexpr const wchar_t DXGI_DLL_NAME[]   = L"dxgi.dll";
static constexpr const wchar_t DX9_DLL_NAME[]    = L"d3d9.dll";
static constexpr const wchar_t DX10_DLL_NAME[]   = L"d3d10.dll";
static constexpr const wchar_t DX11_DLL_NAME[]   = L"d3d11.dll";
static constexpr const wchar_t DX12_DLL_NAME[]   = L"d3d12.dll";
static constexpr const wchar_t OPENGL_DLL_NAME[] = L"opengl32.dll";
static constexpr const wchar_t VULKAN_DLL_NAME[] = L"vulkan-1.dll";

struct DirectX9Driver_t
{
    std::filesystem::path LibraryPath;
    decltype(&IDirect3DDevice9::Release) pfnRelease;
    decltype(&IDirect3DDevice9::Present) pfnPresent;
    decltype(&IDirect3DDevice9::Reset) pfnReset;
    decltype(&IDirect3DDevice9Ex::PresentEx) pfnPresentEx;
    decltype(&IDirect3DDevice9Ex::ResetEx) pfnResetEx;
    decltype(&IDirect3DSwapChain9::Present) pfnSwapChainPresent;
};

struct DirectX10Driver_t
{
    std::filesystem::path LibraryPath;
    decltype(&ID3D10Device::Release) pfnRelease;
    decltype(&IDXGISwapChain::Present) pfnPresent;
    decltype(&IDXGISwapChain::ResizeBuffers) pfnResizeBuffers;
    decltype(&IDXGISwapChain::ResizeTarget) pfnResizeTarget;
    decltype(&IDXGISwapChain1::Present1) pfnPresent1;
};

struct DirectX11Driver_t
{
    std::filesystem::path LibraryPath;
    decltype(&ID3D11Device::Release) pfnRelease;
    decltype(&IDXGISwapChain::Present) pfnPresent;
    decltype(&IDXGISwapChain::ResizeBuffers) pfnResizeBuffers;
    decltype(&IDXGISwapChain::ResizeTarget) pfnResizeTarget;
    decltype(&IDXGISwapChain1::Present1) pfnPresent1;
};

struct DirectX12Driver_t
{
    std::filesystem::path LibraryPath;
    decltype(&IDXGISwapChain::Present) pfnPresent;
    decltype(&IDXGISwapChain::ResizeBuffers) pfnResizeBuffers;
    decltype(&IDXGISwapChain::ResizeTarget) pfnResizeTarget;
    decltype(&IDXGISwapChain1::Present1) pfnPresent1;
    decltype(&IDXGISwapChain3::ResizeBuffers1) pfnResizeBuffer1;
    decltype(&ID3D12CommandQueue::ExecuteCommandLists) pfnExecuteCommandLists;
};

struct OpenGLDriver_t
{
    std::filesystem::path LibraryPath;
    decltype(::SwapBuffers)* wglSwapBuffers;
};

struct VulkanDriver_t
{
    std::filesystem::path LibraryPath;

    std::function<void* (const char*)> vkLoader;
    decltype(::vkAcquireNextImageKHR)* vkAcquireNextImageKHR;
    decltype(::vkAcquireNextImage2KHR)* vkAcquireNextImage2KHR;
    decltype(::vkQueuePresentKHR)* vkQueuePresentKHR;
    decltype(::vkCreateSwapchainKHR)* vkCreateSwapchainKHR;
    decltype(::vkDestroyDevice)* vkDestroyDevice;
};

static std::wstring RandomString(size_t length)
{
    wchar_t random_str[] = L"0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz";
    std::random_device rd;
    std::mt19937_64 gen(rd());

    std::uniform_int_distribution<uint32_t> dis(0, 61);
    std::wstring randomString(length, 0);
    for (int i = 0; i < length; ++i)
        randomString[i] = random_str[dis(gen)];

    return randomString;
}

static std::filesystem::path GetSystemDirectory()
{
    wchar_t buffer[4096]{};

    const auto length = ::GetSystemDirectoryW(
        buffer,
        static_cast<UINT>(std::size(buffer))
    );

    if (length == 0)
        return {};

    std::wstring directory(buffer, length);
    return std::filesystem::path(PathStringToLower(directory));
}

static std::filesystem::path FindPreferedModulePath(const std::filesystem::path& systemDirectory, const std::filesystem::path::string_type& name)
{
    const auto lowerSystemDirectory = PathToLower(systemDirectory);
    const auto lowerName = PathToLower(std::filesystem::path(name));

    auto modules = GetCurrentLoadedLibraries();
    std::filesystem::path result;

    for (auto& modulePath : modules)
    {
        const auto lowerModulePath = PathToLower(modulePath);

        if (lowerModulePath.filename() != lowerName)
            continue;

        if (lowerModulePath.parent_path() == lowerSystemDirectory)
        {
            result.swap(modulePath);
            return result;
        }

        result.swap(modulePath);
    }

    return result;
}

static std::wstring CreateDummyHWND(HWND* dummyHwnd, ATOM* dummyAtom)
{
    auto dummyWindowClassName = RandomString(64);
    HINSTANCE hInst = GetModuleHandleW(nullptr);
    // Register a window class for creating our render window with.
    WNDCLASSEXW windowClass = {};

    windowClass.cbSize = sizeof(WNDCLASSEX);
    windowClass.lpfnWndProc = DefWindowProcW;
    windowClass.hInstance = hInst;
    windowClass.lpszClassName = dummyWindowClassName.c_str();

    *dummyAtom = ::RegisterClassExW(&windowClass);

    if (*dummyAtom > 0)
    {
        *dummyHwnd = ::CreateWindowExW(
            0,
            dummyWindowClassName.c_str(),
            L"",
            WS_OVERLAPPEDWINDOW,
            0,
            0,
            1,
            1,
            NULL,
            NULL,
            hInst,
            nullptr
        );

        assert(dummyHwnd && "Failed to create window");
    }

    return dummyWindowClassName;
}

static void DestroyDummyHWND(HWND dummyWindowHandle, const wchar_t* dummyWindowClassName)
{
    if (dummyWindowHandle != nullptr)
    {
        DestroyWindow(dummyWindowHandle);
        UnregisterClassW(dummyWindowClassName, GetModuleHandleW(nullptr));
    }
}

static void GetDXGIFunctions(IDXGISwapChain* pSwapChain, IDXGISwapChain1* pSwapChain1, IDXGISwapChain3* pSwapChain3,
    decltype(&IDXGISwapChain::Present)* pfnPresent,
    decltype(&IDXGISwapChain::ResizeBuffers)* pfnResizeBuffers,
    decltype(&IDXGISwapChain::ResizeTarget)* pfnResizeTarget,
    decltype(&IDXGISwapChain1::Present1)* pfnPresent1,
    decltype(&IDXGISwapChain3::ResizeBuffers1)* pfnResizeBuffers1)
{
    void** vTable = *reinterpret_cast<void***>(pSwapChain);
    *(void**)pfnPresent = vTable[(int)IDXGISwapChainVTable::Present];
    *(void**)pfnResizeBuffers = vTable[(int)IDXGISwapChainVTable::ResizeBuffers];
    *(void**)pfnResizeTarget = vTable[(int)IDXGISwapChainVTable::ResizeTarget];

    if (pSwapChain1 != nullptr)
    {
        vTable = *reinterpret_cast<void***>(pSwapChain1);
        *(void**)pfnPresent1 = vTable[(int)IDXGISwapChainVTable::Present1];
    }

    if (pSwapChain3 != nullptr)
    {
        vTable = *reinterpret_cast<void***>(pSwapChain3);
        *(void**)pfnResizeBuffers1 = vTable[(int)IDXGISwapChainVTable::ResizeBuffers1];
    }
}

static bool DX9DeviceIsDXVK(IUnknown* pDevice)
{
    ID3D9VkInteropDevice* dxvkDevice9 = nullptr;
    pDevice->QueryInterface(ID3D9VkInteropDeviceGUID, (void**)&dxvkDevice9);
    // Will only work on newer DXVK
    if (dxvkDevice9 == nullptr)
        return false;
    
    dxvkDevice9->Release();
    return true;
}

static bool DXGIDeviceIsDXVK(IUnknown* pDevice)
{
    IDXGIVkInteropDevice* pDxvkInterface = nullptr;
    pDevice->QueryInterface(IDXGIVkInteropDeviceGUID, (void**)&pDxvkInterface);
    if (pDxvkInterface == nullptr)
        return false;

#ifdef INGAMEOVERLAY_USE_SPDLOG
    VkInstance vkInstance;
    VkPhysicalDevice vkPhysicalDevice;
    VkDevice vkDevice;

    pDxvkInterface->GetVulkanHandles(&vkInstance, &vkPhysicalDevice, &vkDevice);

    void* hVulkan = GetLibraryHandle(VULKAN_DLL_NAME);
    if (hVulkan != nullptr)
    {
        auto _vkGetInstanceProcAddr = (decltype(::vkGetInstanceProcAddr)*)GetLibrarySymbol(hVulkan, "vkGetInstanceProcAddr");
        if (_vkGetInstanceProcAddr != nullptr)
        {
            auto _vkGetPhysicalDeviceProperties = (decltype(::vkGetPhysicalDeviceProperties)*)_vkGetInstanceProcAddr(vkInstance, "vkGetPhysicalDeviceProperties");
            if (_vkGetPhysicalDeviceProperties != nullptr)
            {
                VkPhysicalDeviceProperties vkPhysicalDeviceProperties;
                _vkGetPhysicalDeviceProperties(vkPhysicalDevice, &vkPhysicalDeviceProperties);
                INGAMEOVERLAY_INFO("DXVK Device: {}", vkPhysicalDeviceProperties.deviceName);
            }
        }
    }
#endif

    pDxvkInterface->Release();
    return true;
}

static DirectX9Driver_t GetDX9Driver(std::filesystem::path const& directX9LibraryPath, HWND windowHandle)
{
    DirectX9Driver_t driver{};
    HMODULE hD3D9 = (HMODULE)GetLibraryHandle(directX9LibraryPath);
    if (hD3D9 == nullptr)
    {
        INGAMEOVERLAY_WARN("Failed to load {} to setup DX9", directX9LibraryPath);
        return driver;
    }

    IDirect3D9Ex* pD3D = nullptr;
    IDirect3DDevice9* pDevice = nullptr;
    IDirect3DSwapChain9* pSwapChain = nullptr;

    auto Direct3DCreate9Ex = (decltype(::Direct3DCreate9Ex)*)GetLibrarySymbol(hD3D9, "Direct3DCreate9Ex");

    D3DPRESENT_PARAMETERS params = {};
    params.BackBufferWidth = 1;
    params.BackBufferHeight = 1;
    params.hDeviceWindow = windowHandle;
    params.BackBufferCount = 1;
    params.Windowed = TRUE;
    params.SwapEffect = D3DSWAPEFFECT_DISCARD;

    // Without D3DCREATE_FPU_PRESERVE, creating this dummy device switches the x87 FPU of the calling thread to
    // single precision, and releasing the device doesn't restore it. This may be an application thread, whose
    // double computations would then lose precision (reported as a slowdown in Borderlands 1).
    // https://learn.microsoft.com/en-us/windows/win32/direct3d9/d3dcreate
    constexpr DWORD behaviorFlags = D3DCREATE_HARDWARE_VERTEXPROCESSING | D3DCREATE_FPU_PRESERVE;

    if (Direct3DCreate9Ex != nullptr)
    {
        Direct3DCreate9Ex(D3D_SDK_VERSION, &pD3D);
        pD3D->CreateDeviceEx(D3DADAPTER_DEFAULT, D3DDEVTYPE_HAL, NULL, behaviorFlags, &params, NULL, reinterpret_cast<IDirect3DDevice9Ex**>(&pDevice));
    }

    if (pDevice == nullptr)
    {
        if (pD3D != nullptr)
        {
            pD3D->Release();
            pD3D = nullptr;
        }

        Direct3DCreate9Ex = nullptr;
        auto Direct3DCreate9 = (decltype(::Direct3DCreate9)*)GetLibrarySymbol(hD3D9, "Direct3DCreate9");
        if (Direct3DCreate9 != nullptr)
        {
            // D3DDEVTYPE_HAL
            pD3D = reinterpret_cast<IDirect3D9Ex*>(Direct3DCreate9(D3D_SDK_VERSION));
            pD3D->CreateDevice(D3DADAPTER_DEFAULT, D3DDEVTYPE_HAL, NULL, behaviorFlags, &params, &pDevice);
        }
    }

    if (pDevice != nullptr)
    {
        pDevice->GetSwapChain(0, &pSwapChain);

        void** vTable = *reinterpret_cast<void***>(pDevice);
        (void*&)driver.pfnRelease = vTable[(int)IDirect3DDevice9VTable::Release];
        (void*&)driver.pfnPresent = vTable[(int)IDirect3DDevice9VTable::Present];
        (void*&)driver.pfnReset = vTable[(int)IDirect3DDevice9VTable::Reset];

        if (Direct3DCreate9Ex != nullptr)
        {
            (void*&)driver.pfnPresentEx = vTable[(int)IDirect3DDevice9VTable::PresentEx];
            (void*&)driver.pfnResetEx = vTable[(int)IDirect3DDevice9VTable::ResetEx];
        }

        if (pSwapChain != nullptr)
        {
            vTable = *reinterpret_cast<void***>(pSwapChain);
            (void*&)driver.pfnSwapChainPresent = vTable[(int)IDirect3DSwapChain9VTable::Present];
        }

        driver.LibraryPath = GetLibraryPath(hD3D9);
    }

    if (pSwapChain) pSwapChain->Release();
    if (pDevice) pDevice->Release();
    if (pD3D) pD3D->Release();

    return driver;
}

static DirectX10Driver_t GetDX10Driver(std::filesystem::path const& directX10LibraryPath, std::filesystem::path const& dxgiLibraryPath, HWND windowHandle)
{
    DirectX10Driver_t driver{};

    HMODULE hD3D10 = (HMODULE)GetLibraryHandle(directX10LibraryPath);
    if (hD3D10 == nullptr)
    {
        INGAMEOVERLAY_WARN("Failed to load {} to detect DX10", directX10LibraryPath);
        return driver;
    }
    HMODULE dxgi = (HMODULE)GetLibraryHandle(dxgiLibraryPath);
    if (dxgi == nullptr)
    {
        INGAMEOVERLAY_WARN("Failed to load {} to detect DX10", dxgiLibraryPath);
        return driver;
    }

    IDXGISwapChain1* pSwapChain1 = nullptr;
    IDXGISwapChain* pSwapChain = nullptr;
    ID3D10Device* pDevice = nullptr;
    int version = 0;

    IDXGIFactory2* pDXGIFactory = nullptr;

    auto D3D10CreateDevice = (decltype(::D3D10CreateDevice)*)GetLibrarySymbol(hD3D10, "D3D10CreateDevice");
    decltype(CreateDXGIFactory1)* CreateDXGIFactory1 = (decltype(CreateDXGIFactory1))GetLibrarySymbol(dxgi, "CreateDXGIFactory1");

    if (D3D10CreateDevice != nullptr && CreateDXGIFactory1 != nullptr)
    {
        D3D10CreateDevice(NULL, D3D10_DRIVER_TYPE_NULL, NULL, 0, D3D10_SDK_VERSION, &pDevice);
        if (pDevice != nullptr)
        {
            CreateDXGIFactory1(IID_PPV_ARGS(&pDXGIFactory));
            if (pDXGIFactory != nullptr)
            {
                DXGI_SWAP_CHAIN_DESC1 SwapChainDesc = {};
                SwapChainDesc.BufferCount = 2;
                SwapChainDesc.Width = 1;
                SwapChainDesc.Height = 1;
                SwapChainDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
                SwapChainDesc.Stereo = FALSE;
                SwapChainDesc.SampleDesc = { 1, 0 };
                SwapChainDesc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
                SwapChainDesc.Scaling = DXGI_SCALING_NONE;
                SwapChainDesc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
                SwapChainDesc.AlphaMode = DXGI_ALPHA_MODE_UNSPECIFIED;

                pDXGIFactory->CreateSwapChainForHwnd(pDevice, windowHandle, &SwapChainDesc, NULL, NULL, &pSwapChain1);
                pSwapChain = pSwapChain1;
            }
        }
    }

    if (pDXGIFactory) pDXGIFactory->Release();

    if (pDevice != nullptr && pSwapChain == nullptr)
    {
        INGAMEOVERLAY_WARN("Failed to instanciate IDXGISwapChain1, fallback to pure DX10 detection");

        auto D3D10CreateDeviceAndSwapChain = (decltype(::D3D10CreateDeviceAndSwapChain)*)GetLibrarySymbol(hD3D10, "D3D10CreateDeviceAndSwapChain");
        if (D3D10CreateDeviceAndSwapChain != nullptr)
        {
            DXGI_SWAP_CHAIN_DESC SwapChainDesc = {};

            SwapChainDesc.BufferCount = 1;
            SwapChainDesc.BufferDesc.Width = 1;
            SwapChainDesc.BufferDesc.Height = 1;
            SwapChainDesc.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
            SwapChainDesc.BufferDesc.RefreshRate.Numerator = 0;
            SwapChainDesc.BufferDesc.RefreshRate.Denominator = 0;
            SwapChainDesc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
            SwapChainDesc.OutputWindow = windowHandle;
            SwapChainDesc.SampleDesc.Count = 1;
            SwapChainDesc.SampleDesc.Quality = 0;
            SwapChainDesc.Windowed = TRUE;

            D3D10CreateDeviceAndSwapChain(NULL, D3D10_DRIVER_TYPE_NULL, NULL, 0, D3D10_SDK_VERSION, &SwapChainDesc, &pSwapChain, &pDevice);
        }
    }

    if (pSwapChain != nullptr)
    {
        void** vTable = *reinterpret_cast<void***>(pDevice);
        (void*&)driver.pfnRelease = vTable[(int)ID3D10DeviceVTable::Release];

        GetDXGIFunctions(pSwapChain, pSwapChain1, nullptr,
            &driver.pfnPresent,
            &driver.pfnResizeBuffers,
            &driver.pfnResizeTarget,
            &driver.pfnPresent1,
            nullptr);

        driver.LibraryPath = GetLibraryPath(hD3D10);
    }
    else
    {
        INGAMEOVERLAY_WARN("Failed to Hook IDXGISwapChain::Present to detect DX Version");
    }
    if (pDevice)pDevice->Release();
    if (pSwapChain)pSwapChain->Release();

    return driver;
}

static DirectX11Driver_t GetDX11Driver(std::filesystem::path const& directX11LibraryPath, std::filesystem::path const& dxgiLibraryPath, HWND windowHandle)
{
    DirectX11Driver_t driver{};

    HMODULE hD3D11 = (HMODULE)GetLibraryHandle(directX11LibraryPath);
    if (hD3D11 == nullptr)
    {
        INGAMEOVERLAY_WARN("Failed to load {} to detect DX11", directX11LibraryPath);
        return driver;
    }
    HMODULE dxgi = (HMODULE)GetLibraryHandle(dxgiLibraryPath);
    if (dxgi == nullptr)
    {
        INGAMEOVERLAY_WARN("Failed to load {} to detect DX11", dxgiLibraryPath);
        return driver;
    }

    IDXGISwapChain* pSwapChain = nullptr;
    ID3D11Device* pDevice = nullptr;
    int version = 0;

    IDXGIFactory2* pDXGIFactory = nullptr;

    auto D3D11CreateDevice = (decltype(::D3D11CreateDevice)*)GetLibrarySymbol(hD3D11, "D3D11CreateDevice");
    decltype(CreateDXGIFactory1)* CreateDXGIFactory1 = (decltype(CreateDXGIFactory1))GetLibrarySymbol(dxgi, "CreateDXGIFactory1");

    if (D3D11CreateDevice != nullptr && CreateDXGIFactory1 != nullptr)
    {
        D3D11CreateDevice(NULL, D3D_DRIVER_TYPE_NULL, NULL, 0, NULL, 0, D3D11_SDK_VERSION, &pDevice, NULL, NULL);
        if (pDevice != nullptr)
        {
            CreateDXGIFactory1(IID_PPV_ARGS(&pDXGIFactory));
            if (pDXGIFactory != nullptr)
            {
                DXGI_SWAP_CHAIN_DESC1 SwapChainDesc = {};
                SwapChainDesc.BufferCount = 2;
                SwapChainDesc.Width = 1;
                SwapChainDesc.Height = 1;
                SwapChainDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
                SwapChainDesc.Stereo = FALSE;
                SwapChainDesc.SampleDesc = { 1, 0 };
                SwapChainDesc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
                SwapChainDesc.Scaling = DXGI_SCALING_NONE;
                SwapChainDesc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
                SwapChainDesc.AlphaMode = DXGI_ALPHA_MODE_UNSPECIFIED;

                pDXGIFactory->CreateSwapChainForHwnd(pDevice, windowHandle, &SwapChainDesc, NULL, NULL, reinterpret_cast<IDXGISwapChain1**>(&pSwapChain));
            }
        }
    }

    if (pDXGIFactory) pDXGIFactory->Release();

    if (pDevice != nullptr && pSwapChain != nullptr)
    {
        version = 1;
    }
    else
    {
        INGAMEOVERLAY_WARN("Failed to instanciate IDXGISwapChain1, fallback to pure DX11 detection");

        auto D3D11CreateDeviceAndSwapChain = (decltype(::D3D11CreateDeviceAndSwapChain)*)GetLibrarySymbol(hD3D11, "D3D11CreateDeviceAndSwapChain");
        if (D3D11CreateDeviceAndSwapChain != nullptr)
        {
            DXGI_SWAP_CHAIN_DESC SwapChainDesc = {};

            SwapChainDesc.BufferCount = 1;
            SwapChainDesc.BufferDesc.Width = 1;
            SwapChainDesc.BufferDesc.Height = 1;
            SwapChainDesc.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
            SwapChainDesc.BufferDesc.RefreshRate.Numerator = 0;
            SwapChainDesc.BufferDesc.RefreshRate.Denominator = 0;
            SwapChainDesc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
            SwapChainDesc.OutputWindow = windowHandle;
            SwapChainDesc.SampleDesc.Count = 1;
            SwapChainDesc.SampleDesc.Quality = 0;
            SwapChainDesc.Windowed = TRUE;

            D3D11CreateDeviceAndSwapChain(NULL, D3D_DRIVER_TYPE_NULL, NULL, 0, NULL, NULL, D3D11_SDK_VERSION, &SwapChainDesc, &pSwapChain, &pDevice, NULL, NULL);
        }
    }

    if (pSwapChain != nullptr)
    {
        void** vTable = *reinterpret_cast<void***>(pDevice);
        (void*&)driver.pfnRelease = vTable[(int)ID3D11DeviceVTable::Release];

        GetDXGIFunctions(pSwapChain, version > 0 ? reinterpret_cast<IDXGISwapChain1*>(pSwapChain) : nullptr, nullptr,
            &driver.pfnPresent,
            &driver.pfnResizeBuffers,
            &driver.pfnResizeTarget,
            &driver.pfnPresent1,
            nullptr);

        driver.LibraryPath = GetLibraryPath(hD3D11);
    }

    if (pDevice) pDevice->Release();
    if (pSwapChain) pSwapChain->Release();

    return driver;
}

static DirectX12Driver_t GetDX12Driver(std::filesystem::path const& directX12LibraryPath, std::filesystem::path const& dxgiLibraryPath, HWND windowHandle)
{
    DirectX12Driver_t driver{};

    HMODULE hD3D12 = (HMODULE)GetLibraryHandle(directX12LibraryPath);
    if (hD3D12 == nullptr)
    {
        INGAMEOVERLAY_WARN("Failed to load {} to detect DX12", directX12LibraryPath);
        return driver;
    }
    HMODULE dxgi = (HMODULE)GetLibraryHandle(dxgiLibraryPath);
    if (dxgi == nullptr)
    {
        INGAMEOVERLAY_WARN("Failed to load {} to detect DX12", dxgiLibraryPath);
        return driver;
    }

    IDXGIFactory4* pDXGIFactory = nullptr;
    IDXGISwapChain1* pSwapChain = nullptr;
    ID3D12CommandQueue* pCommandQueue = nullptr;
    ID3D12Device* pDevice = nullptr;

    auto D3D12CreateDevice = (decltype(::D3D12CreateDevice)*)GetLibrarySymbol(hD3D12, "D3D12CreateDevice");
    if (D3D12CreateDevice != nullptr)
    {
        INGAMEOVERLAY_DEBUG("Creating D3D12 device...");
        D3D12CreateDevice(NULL, D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&pDevice));

        if (pDevice != nullptr)
        {
            INGAMEOVERLAY_DEBUG("Created D3D12 device!");
            INGAMEOVERLAY_DEBUG("Creating CommandQueue...");

            D3D12_COMMAND_QUEUE_DESC queueDesc = {};
            queueDesc.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
            queueDesc.Flags = D3D12_COMMAND_QUEUE_FLAG_NONE;
            pDevice->CreateCommandQueue(&queueDesc, IID_PPV_ARGS(&pCommandQueue));

            if (pCommandQueue != nullptr)
            {
                INGAMEOVERLAY_DEBUG("Created CommandQueue!");
                decltype(CreateDXGIFactory1)* CreateDXGIFactory1 = (decltype(CreateDXGIFactory1))GetLibrarySymbol(dxgi, "CreateDXGIFactory1");
                if (CreateDXGIFactory1 != nullptr)
                {
                    INGAMEOVERLAY_DEBUG("Creating DXGI Factory...");                    
                    CreateDXGIFactory1(IID_PPV_ARGS(&pDXGIFactory));
                    if (pDXGIFactory != nullptr)
                    {
                        DXGI_SWAP_CHAIN_DESC1 SwapChainDesc = {};
                        SwapChainDesc.BufferCount = 2;
                        SwapChainDesc.Width = 1;
                        SwapChainDesc.Height = 1;
                        SwapChainDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
                        SwapChainDesc.Stereo = FALSE;
                        SwapChainDesc.SampleDesc = { 1, 0 };
                        SwapChainDesc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
                        SwapChainDesc.Scaling = DXGI_SCALING_NONE;
                        SwapChainDesc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
                        SwapChainDesc.AlphaMode = DXGI_ALPHA_MODE_UNSPECIFIED;

                        INGAMEOVERLAY_DEBUG("Created DXGI Factory!");
                        INGAMEOVERLAY_DEBUG("Creating SwapChain...");
                        pDXGIFactory->CreateSwapChainForHwnd(pCommandQueue, windowHandle, &SwapChainDesc, NULL, NULL, &pSwapChain);
                    }
                }
            }
        }//if (pDevice != nullptr)
    }//if (D3D12CreateDevice != nullptr)

    if (pCommandQueue != nullptr && pSwapChain != nullptr)
    {
        INGAMEOVERLAY_DEBUG("Created SwapChain!");
        IDXGISwapChain3* pSwapChain3;

        pSwapChain->QueryInterface(IID_PPV_ARGS(&pSwapChain3));

        {
            void** vTable = *reinterpret_cast<void***>(pCommandQueue);
            (void*&)driver.pfnExecuteCommandLists = vTable[(int)ID3D12CommandQueueVTable::ExecuteCommandLists];
        }

        GetDXGIFunctions(pSwapChain, pSwapChain, pSwapChain3,
            &driver.pfnPresent,
            &driver.pfnResizeBuffers,
            &driver.pfnResizeTarget,
            &driver.pfnPresent1,
            &driver.pfnResizeBuffer1);

        driver.LibraryPath = GetLibraryPath(hD3D12);

        if (pSwapChain3 != nullptr) pSwapChain3->Release();
    }

    if (pSwapChain) pSwapChain->Release();
    if (pDXGIFactory) pDXGIFactory->Release();
    if (pCommandQueue) pCommandQueue->Release();
    if (pDevice) pDevice->Release();

    return driver;
}

static OpenGLDriver_t GetOpenGLDriver(std::filesystem::path const& libraryPath)
{
    OpenGLDriver_t driver{};

    HMODULE hOpenGL = (HMODULE)GetLibraryHandle(libraryPath);
    if (hOpenGL == nullptr)
    {
        INGAMEOVERLAY_WARN("Failed to load {} to detect OpenGL", libraryPath);
        return driver;
    }

    driver.wglSwapBuffers = (decltype(::SwapBuffers)*)GetLibrarySymbol(hOpenGL, "wglSwapBuffers");
    driver.LibraryPath = GetLibraryPath(hOpenGL);
    return driver;
}

static VulkanDriver_t GetVulkanDriver(std::filesystem::path const& vulkanLibraryPath)
{
    VulkanDriver_t driver{};

    void* hVulkan = GetLibraryHandle(vulkanLibraryPath);
    if (hVulkan == nullptr)
    {
        INGAMEOVERLAY_WARN("Failed to load {} to detect Vulkan", vulkanLibraryPath);
        return driver;
    }

    std::function<void* (const char*)> _vkLoader = [hVulkan](const char* symbolName)
    {
        return GetLibrarySymbol(hVulkan, symbolName);
    };

    auto _vkCreateInstance = (decltype(::vkCreateInstance)*)_vkLoader("vkCreateInstance");
    auto _vkDestroyInstance = (decltype(::vkDestroyInstance)*)_vkLoader("vkDestroyInstance");
    auto _vkGetInstanceProcAddr = (decltype(::vkGetInstanceProcAddr)*)_vkLoader("vkGetInstanceProcAddr");
    auto _vkEnumeratePhysicalDevices = (decltype(::vkEnumeratePhysicalDevices)*)_vkLoader("vkEnumeratePhysicalDevices");
    auto _vkGetPhysicalDeviceProperties = (decltype(::vkGetPhysicalDeviceProperties)*)_vkLoader("vkGetPhysicalDeviceProperties");
    auto _vkGetPhysicalDeviceQueueFamilyProperties = (decltype(::vkGetPhysicalDeviceQueueFamilyProperties)*)_vkLoader("vkGetPhysicalDeviceQueueFamilyProperties");
    auto _vkEnumerateDeviceExtensionProperties = (decltype(::vkEnumerateDeviceExtensionProperties)*)_vkLoader("vkEnumerateDeviceExtensionProperties");
    auto _vkCreateDevice = (decltype(::vkCreateDevice)*)_vkLoader("vkCreateDevice");
    auto _vkDestroyDevice = (decltype(::vkDestroyDevice)*)_vkLoader("vkDestroyDevice");
    auto _vkGetDeviceProcAddr = (decltype(::vkGetDeviceProcAddr)*)_vkLoader("vkGetDeviceProcAddr");

    VkInstance _vkInstance = nullptr;
    VkPhysicalDevice _vkPhysicalDevice = nullptr;
    VkDevice _vkDevice = nullptr;

    if (_vkCreateInstance == nullptr ||
        _vkDestroyInstance == nullptr ||
        _vkGetInstanceProcAddr == nullptr ||
        _vkEnumeratePhysicalDevices == nullptr ||
        _vkGetPhysicalDeviceProperties == nullptr ||
        _vkGetPhysicalDeviceQueueFamilyProperties == nullptr ||
        _vkCreateDevice == nullptr ||
        _vkDestroyDevice == nullptr ||
        _vkGetDeviceProcAddr == nullptr)
    {
        return driver;
    }

    {
        VkInstanceCreateInfo info = { };
        const char* instanceExtension = VK_KHR_SURFACE_EXTENSION_NAME;

        info.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
        info.enabledExtensionCount = 1;
        info.ppEnabledExtensionNames = &instanceExtension;

        _vkCreateInstance(&info, nullptr, &_vkInstance);
    }
    {
        uint32_t physicalDeviceCount;
        std::vector<VkPhysicalDevice> physicalDevices;
        VkPhysicalDeviceProperties physicalDeviceProperties;

        _vkEnumeratePhysicalDevices(_vkInstance, &physicalDeviceCount, NULL);
        physicalDevices.resize(physicalDeviceCount);
        _vkEnumeratePhysicalDevices(_vkInstance, &physicalDeviceCount, physicalDevices.data());

        int selectedDevicetype = SelectDeviceTypeStart;

        for (uint32_t i = 0; i < physicalDeviceCount; ++i)
        {
            _vkGetPhysicalDeviceProperties(physicalDevices[i], &physicalDeviceProperties);
            if (!VulkanPhysicalDeviceHasExtension(_vkEnumerateDeviceExtensionProperties, physicalDevices[i], VK_KHR_SWAPCHAIN_EXTENSION_NAME))
                continue;

            if (SelectVulkanPhysicalDeviceType(physicalDeviceProperties.deviceType, selectedDevicetype))
            {
                _vkPhysicalDevice = physicalDevices[i];
                if (physicalDeviceProperties.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU)
                    break;
            }
        }
    }
    int32_t queueFamilyIndex = -1;
    if (_vkPhysicalDevice == nullptr || (queueFamilyIndex = GetVulkanPhysicalDeviceFirstGraphicsQueue(_vkGetPhysicalDeviceQueueFamilyProperties, _vkPhysicalDevice)) == -1)
    {
        _vkDestroyInstance(_vkInstance, nullptr);
        return driver;
    }

    {
        const char* deviceExtension = VK_KHR_SWAPCHAIN_EXTENSION_NAME;
        const float queuePriority = 1.0f;

        VkDeviceQueueCreateInfo queueInfo = { };
        queueInfo.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
        queueInfo.queueFamilyIndex = queueFamilyIndex;
        queueInfo.queueCount = 1;
        queueInfo.pQueuePriorities = &queuePriority;

        VkDeviceCreateInfo createInfo = { };
        createInfo.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
        createInfo.queueCreateInfoCount = 1;
        createInfo.pQueueCreateInfos = &queueInfo;
        createInfo.enabledExtensionCount = 1;
        createInfo.ppEnabledExtensionNames = &deviceExtension;

        if (_vkCreateDevice(_vkPhysicalDevice, &createInfo, nullptr, &_vkDevice) != VkResult::VK_SUCCESS)
        {
            _vkDestroyInstance(_vkInstance, nullptr);
            return driver;
        }
    }

    auto _vkAcquireNextImageKHR = (decltype(::vkAcquireNextImageKHR)*)_vkGetDeviceProcAddr(_vkDevice, "vkAcquireNextImageKHR");
    auto _vkAcquireNextImage2KHR = (decltype(::vkAcquireNextImage2KHR)*)_vkGetDeviceProcAddr(_vkDevice, "vkAcquireNextImage2KHR");
    auto _vkQueuePresentKHR = (decltype(::vkQueuePresentKHR)*)_vkGetDeviceProcAddr(_vkDevice, "vkQueuePresentKHR");
    auto _vkCreateSwapchainKHR = (decltype(::vkCreateSwapchainKHR)*)_vkGetDeviceProcAddr(_vkDevice, "vkCreateSwapchainKHR");

    _vkDestroyDevice(_vkDevice, nullptr);
    _vkDestroyInstance(_vkInstance, nullptr);

    if (_vkAcquireNextImageKHR == nullptr ||
        _vkQueuePresentKHR == nullptr ||
        _vkCreateSwapchainKHR == nullptr)
    {
        return driver;
    }

    driver.vkLoader = std::move(_vkLoader);

    driver.vkAcquireNextImageKHR = _vkAcquireNextImageKHR;
    driver.vkAcquireNextImage2KHR = _vkAcquireNextImage2KHR;
    driver.vkQueuePresentKHR = _vkQueuePresentKHR;
    driver.vkCreateSwapchainKHR = _vkCreateSwapchainKHR;
    driver.vkDestroyDevice = _vkDestroyDevice;

    driver.LibraryPath = GetLibraryPath(hVulkan);
    return driver;
}

static DX9Hook_t* GetDX9RendererHook(DirectX9Driver_t const& driver)
{
    if (driver.pfnPresent == nullptr)
        return nullptr;

    auto rendererHook = DX9Hook_t::Inst();
    rendererHook->SetLibraryPath(driver.LibraryPath);
    rendererHook->LoadFunctions(driver.pfnRelease, driver.pfnPresent, driver.pfnReset, driver.pfnPresentEx, driver.pfnResetEx, driver.pfnSwapChainPresent);
    return rendererHook;
}

static DX10Hook_t* GetDX10RendererHook(DirectX10Driver_t const& driver)
{
    if (driver.pfnPresent == nullptr)
        return nullptr;

    auto rendererHook = DX10Hook_t::Inst();
    rendererHook->SetLibraryPath(driver.LibraryPath);
    rendererHook->LoadFunctions(driver.pfnRelease, driver.pfnPresent, driver.pfnResizeBuffers, driver.pfnResizeTarget, driver.pfnPresent1);
    return rendererHook;
}

static DX11Hook_t* GetDX11RendererHook(DirectX11Driver_t const& driver)
{
    if (driver.pfnPresent == nullptr)
        return nullptr;

    auto rendererHook = DX11Hook_t::Inst();
    rendererHook->SetLibraryPath(driver.LibraryPath);
    rendererHook->LoadFunctions(driver.pfnRelease, driver.pfnPresent, driver.pfnResizeBuffers, driver.pfnResizeTarget, driver.pfnPresent1);
    return rendererHook;
}

static DX12Hook_t* GetDX12RendererHook(DirectX12Driver_t const& driver)
{
    if (driver.pfnPresent == nullptr)
        return nullptr;

    auto rendererHook = DX12Hook_t::Inst();
    rendererHook->SetLibraryPath(driver.LibraryPath);
    rendererHook->LoadFunctions(driver.pfnPresent, driver.pfnResizeBuffers, driver.pfnResizeTarget, driver.pfnPresent1, driver.pfnResizeBuffer1, driver.pfnExecuteCommandLists);
    return rendererHook;
}

static OpenGLHook_t* GetOpenGLRendererHook(OpenGLDriver_t const& driver)
{
    if (driver.wglSwapBuffers == nullptr)
        return nullptr;

    auto rendererHook = OpenGLHook_t::Inst();
    rendererHook->SetLibraryPath(driver.LibraryPath);
    rendererHook->LoadFunctions(driver.wglSwapBuffers);
    return rendererHook;
}

static VulkanHook_t* GetVulkanRendererHook(VulkanDriver_t const& driver)
{
    if (driver.vkQueuePresentKHR == nullptr)
        return nullptr;

    auto rendererHook = VulkanHook_t::Inst();
    rendererHook->SetLibraryPath(driver.LibraryPath);
    rendererHook->LoadFunctions(
        driver.vkLoader,
        driver.vkAcquireNextImageKHR,
        driver.vkAcquireNextImage2KHR,
        driver.vkQueuePresentKHR,
        driver.vkCreateSwapchainKHR,
        driver.vkDestroyDevice);

    return rendererHook;
}

class RendererDetector_t
{
    static RendererDetector_t* _Instance;
public:
    static RendererDetector_t* Inst()
    {
        if (_Instance == nullptr)
        {
            _Instance = new RendererDetector_t;
        }
        return _Instance;
    }

    ~RendererDetector_t()
    {
        StopDetection();

        DestroyDummyHWND(_DummyWindowHandle, _DummyWindowClassName.c_str());
        _DummyWindowHandle = nullptr;

        delete _DX9Hook;
        delete _DX10Hook;
        delete _DX11Hook;
        delete _DX12Hook;
        delete _OpenGLHook;
        delete _VulkanHook;

        _Instance = nullptr;
    }

private:
    std::recursive_mutex _RendererMutex;

    BaseHook_t _DetectionHooks;
    RendererHook_t* _RendererHook;

    bool _DetectionStarted;
    bool _DetectionDone;

    struct DetectionDetails_t
    {
        RendererHookType_t RendererType;
        std::filesystem::path::string_type DllName;
        void (RendererDetector_t::* DetectionProcedure)(std::filesystem::path const&, bool);
    };

    std::array<DetectionDetails_t, 6> RendererLibraries{
        DetectionDetails_t{ RendererHookType_t::OpenGL   , OPENGL_DLL_NAME, &RendererDetector_t::_HookOpenGL },
        DetectionDetails_t{ RendererHookType_t::Vulkan   , VULKAN_DLL_NAME, &RendererDetector_t::_HookVulkan },
        DetectionDetails_t{ RendererHookType_t::DirectX12, DX12_DLL_NAME  , &RendererDetector_t::_HookDX12   },
        DetectionDetails_t{ RendererHookType_t::DirectX11, DX11_DLL_NAME  , &RendererDetector_t::_HookDX11   },
        DetectionDetails_t{ RendererHookType_t::DirectX10, DX10_DLL_NAME  , &RendererDetector_t::_HookDX10   },
        DetectionDetails_t{ RendererHookType_t::DirectX9 , DX9_DLL_NAME   , &RendererDetector_t::_HookDX9    },
    };

    decltype(&IDXGISwapChain::Present)       _IDXGISwapChainPresent;
    decltype(&IDXGISwapChain1::Present1)     _IDXGISwapChain1Present1;
    decltype(&IDirect3DDevice9::Present)     _IDirect3DDevice9Present;
    decltype(&IDirect3DDevice9Ex::PresentEx) _IDirect3DDevice9ExPresentEx;
    decltype(&IDirect3DSwapChain9::Present)  _IDirect3DSwapChain9Present;
    decltype(::SwapBuffers)* _WGLSwapBuffers;
    decltype(::vkQueuePresentKHR)* _VkQueuePresentKHR;

    bool _DXGIHooked;
    bool _DXGI1_2Hooked;
    bool _DX12Hooked;
    bool _DX11Hooked;
    bool _DX10Hooked;
    bool _DX9Hooked;
    bool _OpenGLHooked;
    bool _VulkanHooked;

    DX12Hook_t* _DX12Hook;
    DX11Hook_t* _DX11Hook;
    DX10Hook_t* _DX10Hook;
    DX9Hook_t* _DX9Hook;
    OpenGLHook_t* _OpenGLHook;
    VulkanHook_t* _VulkanHook;

    std::filesystem::path _SystemDirectory;
    HWND _DummyWindowHandle;
    std::wstring _DummyWindowClassName;
    ATOM _DummyWindowAtom;

    RendererDetector_t() :
        _RendererHook(nullptr),
        _DetectionStarted(false),
        _DetectionDone(false),
        _IDXGISwapChainPresent(nullptr),
        _IDXGISwapChain1Present1(nullptr),
        _IDirect3DDevice9Present(nullptr),
        _IDirect3DDevice9ExPresentEx(nullptr),
        _IDirect3DSwapChain9Present(nullptr),
        _WGLSwapBuffers(nullptr),
        _VkQueuePresentKHR(nullptr),
        _DXGIHooked(false),
        _DXGI1_2Hooked(false),
        _DX12Hooked(false),
        _DX11Hooked(false),
        _DX10Hooked(false),
        _DX9Hooked(false),
        _OpenGLHooked(false),
        _VulkanHooked(false),
        _DX9Hook(nullptr),
        _DX10Hook(nullptr),
        _DX11Hook(nullptr),
        _DX12Hook(nullptr),
        _OpenGLHook(nullptr),
        _VulkanHook(nullptr),
        _SystemDirectory(GetSystemDirectory()),
        _DummyWindowHandle(nullptr),
        _DummyWindowClassName(RandomString(64)),
        _DummyWindowAtom(0)
    {
    }

    template<typename T>
    void _HookDetected(T*& detected_renderer)
    {
        _DetectionHooks.UnhookAll();
        _RendererHook = static_cast<InGameOverlay::RendererHook_t*>(detected_renderer);
        detected_renderer = nullptr;
        _DetectionDone = true;
    }

    void _DeduceDXVersionFromSwapChain(IDXGISwapChain* pSwapChain)
    {
        IUnknown* pDevice = nullptr;

        if (_DX12Hooked)
        {
            pSwapChain->GetDevice(IID_PPV_ARGS(reinterpret_cast<ID3D12Device**>(&pDevice)));
        }
        if (pDevice != nullptr)
        {
            // DXVK doesn't support (yet) DX12, vkd3d is used instead.
            INGAMEOVERLAY_DEBUG("Detected DX12");
            _HookDetected(_DX12Hook);
        }
        else
        {
            if (_DX11Hooked)
            {
                pSwapChain->GetDevice(IID_PPV_ARGS(reinterpret_cast<ID3D11Device**>(&pDevice)));
                if (pDevice != nullptr && _DX10Hooked)
                {
                    // It seems that when you are using a DX10 device, sometimes, the swapchain has a DX11 device.
                    ID3D10Device* pD10Device = nullptr;
                    pSwapChain->GetDevice(IID_PPV_ARGS(&pD10Device));
                    if (pD10Device != nullptr)
                    {
                        pDevice->Release();
                        pD10Device->Release();
                        pDevice = nullptr;
                    }
                }
            }
            if (pDevice != nullptr)
            {
                if (DXGIDeviceIsDXVK(pDevice))
                {
                    _DX11Hook->SetDXVK();
                    INGAMEOVERLAY_DEBUG("Detected DX11 (DXVK)");
                }
                else
                {
                    INGAMEOVERLAY_DEBUG("Detected DX11");
                }
                _HookDetected(_DX11Hook);
            }
            else
            {
                if (_DX10Hooked)
                {
                    pSwapChain->GetDevice(IID_PPV_ARGS(reinterpret_cast<ID3D10Device**>(&pDevice)));
                }
                if (pDevice != nullptr)
                {
                    if (DXGIDeviceIsDXVK(pDevice))
                    {
                        _DX10Hook->SetDXVK();
                        INGAMEOVERLAY_DEBUG("Detected DX10 (DXVK)");
                    }
                    else
                    {
                        INGAMEOVERLAY_DEBUG("Detected DX10");
                    }
                    _HookDetected(_DX10Hook);
                }
            }
        }
        if (pDevice != nullptr)
        {
            pDevice->Release();
        }
    }

    static HRESULT STDMETHODCALLTYPE _MyIDXGISwapChainPresent(IDXGISwapChain* _this, UINT SyncInterval, UINT Flags)
    {
        auto inst = Inst();
        HRESULT res;
        // It appears that (NVidia at least) calls IDXGISwapChain when calling OpenGL or Vulkan SwapBuffers.
        // So only lock when OpenGL or Vulkan hasn't already locked the mutex.
        std::lock_guard<std::recursive_mutex> lk(inst->_RendererMutex);

        INGAMEOVERLAY_INFO("IDXGISwapChain::Present");
        res = (_this->*inst->_IDXGISwapChainPresent)(SyncInterval, Flags);
        if (!inst->_DetectionStarted || inst->_DetectionDone)
            return res;

        inst->_DeduceDXVersionFromSwapChain(_this);

        return res;
    }

    static HRESULT STDMETHODCALLTYPE _MyIDXGISwapChainPresent1(IDXGISwapChain1* _this, UINT SyncInterval, UINT Flags, const DXGI_PRESENT_PARAMETERS* pPresentParameters)
    {
        auto inst = Inst();
        HRESULT res;
        // It appears that (NVidia at least) calls IDXGISwapChain when calling OpenGL or Vulkan SwapBuffers.
        // So only lock when OpenGL or Vulkan hasn't already locked the mutex.
        std::lock_guard<std::recursive_mutex> lk(inst->_RendererMutex);

        INGAMEOVERLAY_INFO("IDXGISwapChain::Present1");
        res = (_this->*inst->_IDXGISwapChain1Present1)(SyncInterval, Flags, pPresentParameters);
        if (!inst->_DetectionStarted || inst->_DetectionDone)
            return res;

        inst->_DeduceDXVersionFromSwapChain(_this);

        return res;
    }

    static HRESULT STDMETHODCALLTYPE _MyDX9Present(IDirect3DDevice9* _this, CONST RECT* pSourceRect, CONST RECT* pDestRect, HWND hDestWindowOverride, CONST RGNDATA* pDirtyRegion)
    {
        auto inst = Inst();
        std::lock_guard<std::recursive_mutex> lk(inst->_RendererMutex);

        INGAMEOVERLAY_INFO("IDirect3DDevice9::Present");
        auto res = (_this->*inst->_IDirect3DDevice9Present)(pSourceRect, pDestRect, hDestWindowOverride, pDirtyRegion);
        if (!inst->_DetectionStarted || inst->_DetectionDone)
            return res;

        if (DX9DeviceIsDXVK(_this))
        {
            inst->_DX9Hook->SetDXVK();
            INGAMEOVERLAY_DEBUG("Detected DX9 (DXVK)");
        }
        else
        {
            INGAMEOVERLAY_DEBUG("Detected DX9");
        }

        inst->_HookDetected(inst->_DX9Hook);

        return res;
    }

    static HRESULT STDMETHODCALLTYPE _MyDX9PresentEx(IDirect3DDevice9Ex* _this, CONST RECT* pSourceRect, CONST RECT* pDestRect, HWND hDestWindowOverride, CONST RGNDATA* pDirtyRegion, DWORD dwFlags)
    {
        auto inst = Inst();
        std::lock_guard<std::recursive_mutex> lk(inst->_RendererMutex);

        INGAMEOVERLAY_INFO("IDirect3DDevice9Ex::PresentEx");
        auto res = (_this->*inst->_IDirect3DDevice9ExPresentEx)(pSourceRect, pDestRect, hDestWindowOverride, pDirtyRegion, dwFlags);
        if (!inst->_DetectionStarted || inst->_DetectionDone)
            return res;

        if (DX9DeviceIsDXVK(_this))
        {
            inst->_DX9Hook->SetDXVK();
            INGAMEOVERLAY_DEBUG("Detected DX9 (DXVK)");
        }
        else
        {
            INGAMEOVERLAY_DEBUG("Detected DX9");
        }
        inst->_HookDetected(inst->_DX9Hook);

        return res;
    }

    static HRESULT STDMETHODCALLTYPE _MyDX9SwapChainPresent(IDirect3DSwapChain9* _this, CONST RECT* pSourceRect, CONST RECT* pDestRect, HWND hDestWindowOverride, CONST RGNDATA* pDirtyRegion, DWORD dwFlags)
    {
        auto inst = Inst();
        // Some implementations redirect to DX9 swapchain.
        std::lock_guard<std::recursive_mutex> lk(inst->_RendererMutex);

        INGAMEOVERLAY_INFO("IDirect3DSwapChain9::Present");
        auto res = (_this->*inst->_IDirect3DSwapChain9Present)(pSourceRect, pDestRect, hDestWindowOverride, pDirtyRegion, dwFlags);
        if (!inst->_DetectionStarted || inst->_DetectionDone)
            return res;

        IDirect3DDevice9 *pDevice;
        if (SUCCEEDED(_this->GetDevice(&pDevice)))
        {
            if (DX9DeviceIsDXVK(pDevice))
            {
                inst->_DX9Hook->SetDXVK();
                INGAMEOVERLAY_DEBUG("Detected DX9 (DXVK)");
            }
            else
            {
                INGAMEOVERLAY_DEBUG("Detected DX9");
            }

            pDevice->Release();
        }
        else
        {
            INGAMEOVERLAY_DEBUG("Detected DX9");
        }
        
        inst->_HookDetected(inst->_DX9Hook);

        return res;
    }

    static BOOL WINAPI _MyWGLSwapBuffers(HDC hDC)
    {
        auto inst = Inst();
        std::lock_guard<std::recursive_mutex> lk(inst->_RendererMutex);

        INGAMEOVERLAY_INFO("wglSwapBuffers");

		// On Windows with NVidia, there is a deadlock in WinAPI if you call wglGetProcAddress AFTER a wglSwapBuffers call,
        // so we need to load glad before calling the original wglSwapBuffers.
        auto openglCandidate = (gladLoaderLoadGL() >= GLAD_MAKE_VERSION(3, 1));

        auto res = inst->_WGLSwapBuffers(hDC);
        if (!inst->_DetectionStarted || inst->_DetectionDone)
            return res;

        if (openglCandidate)
            inst->_HookDetected(inst->_OpenGLHook);

        return res;
    }

    static VkResult VKAPI_CALL _MyvkQueuePresentKHR(VkQueue queue, const VkPresentInfoKHR* pPresentInfo)
    {
        auto inst = Inst();
        std::lock_guard<std::recursive_mutex> lk(inst->_RendererMutex);

        INGAMEOVERLAY_INFO("vkQueuePresentKHR");
        auto res = inst->_VkQueuePresentKHR(queue, pPresentInfo);
        if (!inst->_DetectionStarted || !inst->_VulkanHooked || inst->_DetectionDone)
            return res;

        INGAMEOVERLAY_DEBUG("Detected Vulkan");
        inst->_HookDetected(inst->_VulkanHook);

        return res;
    }

    void _HookDXGI(decltype(&IDXGISwapChain::Present) pfnPresent, decltype(&IDXGISwapChain1::Present1) pfnPresent1)
    {
        if (!_DXGIHooked && pfnPresent != nullptr)
        {
            _DXGIHooked = true;

            _IDXGISwapChainPresent = pfnPresent;
            _DetectionHooks.BeginHook();
            TRY_HOOK_FUNCTION(_IDXGISwapChainPresent, &RendererDetector_t::_MyIDXGISwapChainPresent);
            _DetectionHooks.EndHook();
        }
        if (!_DXGI1_2Hooked && pfnPresent1 != nullptr)
        {
            _DXGI1_2Hooked = true;

            _IDXGISwapChain1Present1 = pfnPresent1;
            _DetectionHooks.BeginHook();
            TRY_HOOK_FUNCTION(_IDXGISwapChain1Present1, &RendererDetector_t::_MyIDXGISwapChainPresent1);
            _DetectionHooks.EndHook();
        }
    }

    void _HookDX9Present(
        decltype(&IDirect3DDevice9::Present) pPresent,
        decltype(&IDirect3DDevice9Ex::PresentEx) pPresentEx,
        decltype(&IDirect3DSwapChain9::Present) pSwapChainPresent)
    {
        _IDirect3DDevice9Present = pPresent;

        _DetectionHooks.BeginHook();
        TRY_HOOK_FUNCTION(_IDirect3DDevice9Present, &RendererDetector_t::_MyDX9Present);
        _DetectionHooks.EndHook();

        if (pPresentEx != nullptr)
        {
            _IDirect3DDevice9ExPresentEx = pPresentEx;

            _DetectionHooks.BeginHook();
            TRY_HOOK_FUNCTION(_IDirect3DDevice9ExPresentEx, &RendererDetector_t::_MyDX9PresentEx);
            _DetectionHooks.EndHook();
        }

        if (pSwapChainPresent != nullptr)
        {
            _IDirect3DSwapChain9Present = pSwapChainPresent;

            _DetectionHooks.BeginHook();
            TRY_HOOK_FUNCTION(_IDirect3DSwapChain9Present, &RendererDetector_t::_MyDX9SwapChainPresent);
            _DetectionHooks.EndHook();
        }
    }
    void _HookDX9(std::filesystem::path const& libraryPath, bool preferSystemLibraries)
    {
        if (!_DX9Hooked)
        {
            auto driver = GetDX9Driver(libraryPath, _DummyWindowHandle);
            _DX9Hook = GetDX9RendererHook(driver);
            if (_DX9Hook != nullptr)
            {
                INGAMEOVERLAY_INFO("Hooked D3D9::Present to detect DX Version");
                _DX9Hooked = true;

                _HookDX9Present(driver.pfnPresent, driver.pfnPresentEx, driver.pfnSwapChainPresent);
            }
            else
            {
                INGAMEOVERLAY_WARN("Failed to hook D3D9::Present to detect DX Version");
            }
        }
    }

    void _HookDX10(std::filesystem::path const& libraryPath, bool preferSystemLibraries)
    {
        if (!_DX10Hooked)
        {
            auto driver = GetDX10Driver(libraryPath, preferSystemLibraries ? FindPreferedModulePath(_SystemDirectory, DXGI_DLL_NAME) : DXGI_DLL_NAME, _DummyWindowHandle);
            _DX10Hook = GetDX10RendererHook(driver);
            if (_DX10Hook != nullptr)
            {
                INGAMEOVERLAY_INFO("Hooked IDXGISwapChain::Present to detect DX Version");
                _DX10Hooked = true;

                _HookDXGI(driver.pfnPresent, driver.pfnPresent1);
            }
            else
            {
                INGAMEOVERLAY_WARN("Failed to Hook IDXGISwapChain::Present to detect DX Version");
            }
        }
    }

    void _HookDX11(std::filesystem::path const& libraryPath, bool preferSystemLibraries)
    {
        if (!_DX11Hooked)
        {
            auto driver = GetDX11Driver(libraryPath, preferSystemLibraries ? FindPreferedModulePath(_SystemDirectory, DXGI_DLL_NAME) : DXGI_DLL_NAME, _DummyWindowHandle);
            _DX11Hook = GetDX11RendererHook(driver);
            if (_DX11Hook != nullptr)
            {
                INGAMEOVERLAY_INFO("Hooked IDXGISwapChain::Present to detect DX Version");
                _DX11Hooked = true;

                _HookDXGI(driver.pfnPresent, driver.pfnPresent1);
            }
            else
            {
                INGAMEOVERLAY_WARN("Failed to Hook IDXGISwapChain::Present to detect DX Version");
            }
        }
    }

    void _HookDX12(std::filesystem::path const& libraryPath, bool preferSystemLibraries)
    {
        if (!_DX12Hooked)
        {
            auto driver = GetDX12Driver(libraryPath, preferSystemLibraries ? FindPreferedModulePath(_SystemDirectory, DXGI_DLL_NAME) : DXGI_DLL_NAME, _DummyWindowHandle);
            _DX12Hook = GetDX12RendererHook(driver);
            if (_DX12Hook != nullptr)
            {
                INGAMEOVERLAY_INFO("Hooked IDXGISwapChain::Present to detect DX Version");
                _DX12Hooked = true;

                _HookDXGI(driver.pfnPresent, driver.pfnPresent1);
            }
            else
            {
                INGAMEOVERLAY_WARN("Failed to Hook IDXGISwapChain::Present to detect DX Version");
            }
        }
    }

    void _HookOpenGL(std::filesystem::path const& libraryPath, bool preferSystemLibraries)
    {
        if (!_OpenGLHooked)
        {
            auto driver = GetOpenGLDriver(libraryPath);
            _OpenGLHook = GetOpenGLRendererHook(driver);
            if (_OpenGLHook != nullptr)
            {
                INGAMEOVERLAY_INFO("Hooked wglSwapBuffers to detect OpenGL");
                _OpenGLHooked = true;

                _WGLSwapBuffers = driver.wglSwapBuffers;

                _DetectionHooks.BeginHook();
                TRY_HOOK_FUNCTION(_WGLSwapBuffers, &RendererDetector_t::_MyWGLSwapBuffers);
                _DetectionHooks.EndHook();
            }
            else
            {
                INGAMEOVERLAY_WARN("Failed to Hook wglSwapBuffers to detect OpenGL");
            }
        }
    }

    void _HookVulkan(std::filesystem::path const& libraryPath, bool preferSystemLibraries)
    {
        if (!_VulkanHooked)
        {
            auto driver = GetVulkanDriver(libraryPath);
            _VulkanHook = GetVulkanRendererHook(driver);
            if (_VulkanHook != nullptr)
            {
                INGAMEOVERLAY_INFO("Hooked vkQueuePresentKHR to detect Vulkan");
                _VulkanHooked = true;

                _VkQueuePresentKHR = driver.vkQueuePresentKHR;

                _DetectionHooks.BeginHook();
                TRY_HOOK_FUNCTION(_VkQueuePresentKHR, &RendererDetector_t::_MyvkQueuePresentKHR);
                _DetectionHooks.EndHook();
            }
            else
            {
                INGAMEOVERLAY_WARN("Failed to Hook vkQueuePresentKHR to detect Vulkan");
            }
        }
    }

    bool _EnterDetection()
    {
        // DetectRenderer is polled: keep the window of the detection in progress.
        if (_DummyWindowHandle != nullptr)
            return true;

        _DummyWindowClassName = CreateDummyHWND(&_DummyWindowHandle, &_DummyWindowAtom);
        return _DummyWindowHandle != nullptr;
    }

    void _ExitDetection()
    {
        DestroyDummyHWND(_DummyWindowHandle, _DummyWindowClassName.c_str());
        _DummyWindowHandle = nullptr;

        _DetectionDone = true;
        _DetectionHooks.UnhookAll();

        _DXGIHooked    = false;
        _DXGI1_2Hooked = false;
        _DX12Hooked    = false;
        _DX11Hooked    = false;
        _DX10Hooked    = false;
        _DX9Hooked     = false;
        _OpenGLHooked  = false;
        _VulkanHooked  = false;

        delete _DX9Hook   ; _DX9Hook    = nullptr;
        delete _DX10Hook  ; _DX10Hook   = nullptr;
        delete _DX11Hook  ; _DX11Hook   = nullptr;
        delete _DX12Hook  ; _DX12Hook   = nullptr;
        delete _OpenGLHook; _OpenGLHook = nullptr;
        delete _VulkanHook; _VulkanHook = nullptr;
    }

public:
    bool DetectRenderer(bool restart, RendererHookType_t rendererToDetect, bool preferSystemLibraries)
    {
        auto wantsContinue = false;

        {
            std::lock_guard<std::recursive_mutex> lk(_RendererMutex);

            if (_DetectionDone)
            {
                if (_RendererHook != nullptr || !restart)
                {
                    _ExitDetection();
                    return wantsContinue;
                }

                _DetectionStarted = false;
                _DetectionDone = false;
            }

            wantsContinue = true;

            if (!_EnterDetection())
                return wantsContinue;
        }

        INGAMEOVERLAY_TRACE("Started renderer detection.");
        for (auto const& library : RendererLibraries)
        {
            if ((rendererToDetect & library.RendererType) != library.RendererType)
                continue;

            auto libraryPath = preferSystemLibraries ? FindPreferedModulePath(_SystemDirectory, library.DllName) : std::filesystem::path(library.DllName);
            if (!libraryPath.empty())
            {
                void* libraryHandle = GetLibraryHandle(libraryPath);
                if (libraryHandle != nullptr)
                {
                    INGAMEOVERLAY_DEBUG("Waiting for renderer mutex for {}...", libraryPath);
                    std::lock_guard<std::recursive_mutex> lk(_RendererMutex);
                    INGAMEOVERLAY_DEBUG("Got renderer mutex for {}...", libraryPath);
                    if (_DetectionDone)
                        break;

                    (this->*library.DetectionProcedure)(GetLibraryPath(libraryHandle), preferSystemLibraries);
                }
            }
        }
        INGAMEOVERLAY_TRACE("Exited renderer detection.");

        // Needed to process our dummy window message, because some applications send it message and they need to be answered else it hangs the sender.
        MSG windowMessage{};
        while (PeekMessageW(&windowMessage, _DummyWindowHandle, 0, 0, PM_REMOVE) != FALSE);

        {
            std::lock_guard<std::recursive_mutex> lk(_RendererMutex);
            _DetectionStarted = true;

            if (_DetectionDone)
            {
                wantsContinue = false;
                _ExitDetection();
            }
        }

        return wantsContinue;
    }

    void StopDetection()
    {
        std::lock_guard<std::recursive_mutex> lk(_RendererMutex);
        _DetectionDone = true;
    }

    RendererHook_t* GetDetectedRenderer()
    {
        std::lock_guard<std::recursive_mutex> lk(_RendererMutex);
        if (!_DetectionDone)
            return nullptr;

        return _RendererHook;
    }
};

RendererDetector_t* RendererDetector_t::_Instance = nullptr;

#ifdef INGAMEOVERLAY_USE_SPDLOG

static inline void SetupSpdLog()
{   
    static std::once_flag once;
    std::call_once(once, []()
    {
        auto sinks = std::make_shared<spdlog::sinks::dist_sink_mt>();

#if defined(INGAMEOVERLAY_OS_WINDOWS) && defined(_DEBUG)
        sinks->add_sink(std::make_shared<spdlog::sinks::msvc_sink_mt>());
#endif

        sinks->add_sink(std::make_shared<spdlog::sinks::stdout_color_sink_mt>());

        auto logger = std::make_shared<spdlog::logger>(INGAMEOVERLAY_SPDLOG_LOGGER_NAME, sinks);

        logger->set_pattern(INGAMEOVERLAY_SPDLOG_LOG_FORMAT);
        logger->set_level(spdlog::level::trace);
        logger->flush_on(spdlog::level::trace);

        SetLogger(logger);
    });
}

#endif

bool DetectRenderer(bool restart, RendererHookType_t rendererToDetect, bool preferSystemLibraries)
{
#ifdef INGAMEOVERLAY_USE_SPDLOG
    SetupSpdLog();
#endif
    return RendererDetector_t::Inst()->DetectRenderer(restart, rendererToDetect, preferSystemLibraries);
}

void StopRendererDetection()
{
#ifdef INGAMEOVERLAY_USE_SPDLOG
    SetupSpdLog();
#endif
    RendererDetector_t::Inst()->StopDetection();
}

RendererHook_t* GetDetectedRenderer()
{
#ifdef INGAMEOVERLAY_USE_SPDLOG
    SetupSpdLog();
#endif
    return RendererDetector_t::Inst()->GetDetectedRenderer();
}

RendererHook_t* GetRenderer(RendererHookType_t rendererToDetect, bool preferSystemLibraries)
{
#ifdef INGAMEOVERLAY_USE_SPDLOG
    SetupSpdLog();
#endif
    RendererHook_t* rendererHook = nullptr;

    switch (rendererToDetect)
    {
        case RendererHookType_t::DirectX9:
        case RendererHookType_t::DirectX10:
        case RendererHookType_t::DirectX11:
        case RendererHookType_t::DirectX12:
        {
            HWND dummyWindow{};
            ATOM dummyAtom{};
            auto dummyWindowName = CreateDummyHWND(&dummyWindow, &dummyAtom);
            MSG windowMessage;

            switch (rendererToDetect)
            {
                case RendererHookType_t::DirectX9:
                {
                    std::filesystem::path libraryPath = preferSystemLibraries ? FindPreferedModulePath(GetSystemDirectory(), DX9_DLL_NAME) : DX9_DLL_NAME;
                    if (!libraryPath.empty())
                    {
                        rendererHook = GetDX9RendererHook(GetDX9Driver(libraryPath, dummyWindow));
                    }
                }
                break;

                case RendererHookType_t::DirectX10:
                {
                    std::filesystem::path libraryPath = preferSystemLibraries ? FindPreferedModulePath(GetSystemDirectory(), DX10_DLL_NAME) : DX10_DLL_NAME;
                    std::filesystem::path dxgiLibraryPath = preferSystemLibraries ? FindPreferedModulePath(GetSystemDirectory(), DXGI_DLL_NAME) : DXGI_DLL_NAME;
                    if (!libraryPath.empty())
                    {
                        rendererHook = GetDX10RendererHook(GetDX10Driver(libraryPath, dxgiLibraryPath, dummyWindow));
                    }
                }
                break;

                case RendererHookType_t::DirectX11:
                {
                    std::filesystem::path libraryPath = preferSystemLibraries ? FindPreferedModulePath(GetSystemDirectory(), DX11_DLL_NAME) : DX11_DLL_NAME;
                    std::filesystem::path dxgiLibraryPath = preferSystemLibraries ? FindPreferedModulePath(GetSystemDirectory(), DXGI_DLL_NAME) : DXGI_DLL_NAME;
                    if (!libraryPath.empty())
                    {
                        rendererHook = GetDX11RendererHook(GetDX11Driver(libraryPath, dxgiLibraryPath, dummyWindow));
                    }
                }
                break;

                case RendererHookType_t::DirectX12:
                {
                    std::filesystem::path libraryPath = preferSystemLibraries ? FindPreferedModulePath(GetSystemDirectory(), DX12_DLL_NAME) : DX12_DLL_NAME;
                    std::filesystem::path dxgiLibraryPath = preferSystemLibraries ? FindPreferedModulePath(GetSystemDirectory(), DXGI_DLL_NAME) : DXGI_DLL_NAME;
                    if (!libraryPath.empty())
                    {
                        rendererHook = GetDX12RendererHook(GetDX12Driver(libraryPath, dxgiLibraryPath, dummyWindow));
                    }
                }
                break;
            }

            while (PeekMessageW(&windowMessage, dummyWindow, 0, 0, PM_REMOVE) != FALSE);
            DestroyDummyHWND(dummyWindow, dummyWindowName.data());
        }
        break;

        case RendererHookType_t::OpenGL:
        {
            std::filesystem::path libraryPath = preferSystemLibraries ? FindPreferedModulePath(GetSystemDirectory(), OPENGL_DLL_NAME) : OPENGL_DLL_NAME;
            if (!libraryPath.empty())
            {
                rendererHook = GetOpenGLRendererHook(GetOpenGLDriver(libraryPath));
            }
        }
        break;

        case RendererHookType_t::Vulkan:
        {
            std::filesystem::path libraryPath = preferSystemLibraries ? FindPreferedModulePath(GetSystemDirectory(), VULKAN_DLL_NAME) : VULKAN_DLL_NAME;
            if (!libraryPath.empty())
            {
                rendererHook = GetVulkanRendererHook(GetVulkanDriver(libraryPath));
            }
        }
        break;
    }

    return rendererHook;
}

void FreeDetector()
{
#ifdef INGAMEOVERLAY_USE_SPDLOG
    SetupSpdLog();
#endif
    delete RendererDetector_t::Inst();
}

}// namespace InGameOverlay