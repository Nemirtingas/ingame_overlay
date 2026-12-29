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

#include "DX12Hook.h"
#include "../WindowHook.h"

#include <imgui.h>
#include <imgui_internal.h>
#include <limits>
#include <backends/imgui_impl_dx12.h>

#include <new>

#include "ComDestructionNotifier.h"

namespace InGameOverlay {

struct DX12Texture_t : RendererTexture_t {
    D3D12_CPU_DESCRIPTOR_HANDLE CpuHandle = {};
    ID3D12Resource* pTexture = nullptr;
    uint32_t Id = 0;
};

// A submitted upload without a completion proof cannot safely release its command objects or
// resources. Keep these references for process lifetime when the owning hook is torn down.
static void RetainAbandonedDX12Upload(
    const std::vector<std::shared_ptr<RendererTexture_t>>& resources,
    ID3D12Resource*& uploadBuffer,
    ID3D12CommandQueue* commandQueue,
    ID3D12CommandAllocator* commandAllocator,
    ID3D12GraphicsCommandList* commandList,
    ID3D12Fence* fence)
{
    static auto* retainedResources = new std::vector<std::shared_ptr<RendererTexture_t>>();
    static auto* retainedObjects = new std::vector<IUnknown*>();

    retainedResources->insert(retainedResources->end(), resources.begin(), resources.end());
    IUnknown* objects[] = { uploadBuffer, commandQueue, commandAllocator, commandList, fence };
    for (auto* object : objects)
    {
        if (object != nullptr)
        {
            object->AddRef();
            retainedObjects->push_back(object);
        }
    }
    uploadBuffer = nullptr;
}

#define TRY_HOOK_FUNCTION(NAME) do { if (!HookFunc(std::make_pair<void**, void*>(&(void*&)_##NAME, (void*)&DX12Hook_t::_My##NAME))) { \
    INGAMEOVERLAY_ERROR("Failed to hook {}", #NAME);\
} } while(0)

#define TRY_HOOK_FUNCTION_OR_FAIL(NAME) do { if (!HookFunc(std::make_pair<void**, void*>(&(void*&)_##NAME, (void*)&DX12Hook_t::_My##NAME))) { \
    INGAMEOVERLAY_ERROR("Failed to hook {}", #NAME);\
    UnhookAll();\
    return false;\
} } while(0)

DX12Hook_t* DX12Hook_t::_Instance = nullptr;

static_assert(sizeof(D3D12_GPU_DESCRIPTOR_HANDLE::ptr) == sizeof(ImTextureID), "sizeof(D3D12_GPU_DESCRIPTOR_HANDLE::ptr) must match sizeof(ImTextureID)");

template<typename T>
static inline void SafeRelease(T*& pUnk)
{
    if (pUnk != nullptr)
    {
        pUnk->Release();
        pUnk = nullptr;
    }
}

static InGameOverlay::ScreenshotDataFormat_t RendererFormatToScreenshotFormat(DXGI_FORMAT format)
{
    switch (format)
    {
        case DXGI_FORMAT_R8G8B8A8_UNORM     : return InGameOverlay::ScreenshotDataFormat_t::R8G8B8A8;
        case DXGI_FORMAT_B8G8R8A8_UNORM     : return InGameOverlay::ScreenshotDataFormat_t::B8G8R8A8;
        case DXGI_FORMAT_B8G8R8X8_UNORM     : return InGameOverlay::ScreenshotDataFormat_t::B8G8R8X8;
        case DXGI_FORMAT_R10G10B10A2_UNORM  : return InGameOverlay::ScreenshotDataFormat_t::R10G10B10A2;
        case DXGI_FORMAT_B5G6R5_UNORM       : return InGameOverlay::ScreenshotDataFormat_t::B5G6R5;
        case DXGI_FORMAT_B5G5R5A1_UNORM     : return InGameOverlay::ScreenshotDataFormat_t::B5G5R5A1;
        case DXGI_FORMAT_R16G16B16A16_FLOAT : return InGameOverlay::ScreenshotDataFormat_t::R16G16B16A16_FLOAT;
        case DXGI_FORMAT_R16G16B16A16_UNORM : return InGameOverlay::ScreenshotDataFormat_t::R16G16B16A16_UNORM;
        case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB: return InGameOverlay::ScreenshotDataFormat_t::R8G8B8A8;
        case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB: return InGameOverlay::ScreenshotDataFormat_t::B8G8R8A8;
        case DXGI_FORMAT_B8G8R8X8_UNORM_SRGB: return InGameOverlay::ScreenshotDataFormat_t::B8G8R8X8;
        default:                              return InGameOverlay::ScreenshotDataFormat_t::Unknown;
    }
}

static inline uint32_t MakeHeapId(uint32_t heapIndex, uint32_t usedIndex)
{
    return (heapIndex << 16) | usedIndex;
}

static inline uint32_t GetHeapIndex(uint32_t heapId)
{
    return heapId >> 16;
}

static inline uint32_t GetHeapUsedIndex(uint32_t heapId)
{
    return heapId & 0xffff;
}

bool DX12Hook_t::StartHook(std::function<void()> keyCombinationCallback, ToggleKey toggleKeys[], int toggleKeysCount, /*ImFontAtlas* */ void* imguiFontAtlas)
{
    if (!_Hooked)
    {
        if (_IDXGISwapChainPresent == nullptr || _IDXGISwapChainResizeTarget == nullptr || _IDXGISwapChainResizeBuffers == nullptr || _ID3D12CommandQueueExecuteCommandLists == nullptr)
        {
            INGAMEOVERLAY_WARN("Failed to hook DirectX 12: Rendering functions missing.");
            return false;
        }

        // HookFunction/method_setImplementation publishes callbacks immediately (BeginHook/EndHook
        // are not a transaction). A first present may run before StartHook returns.
        _ImGuiFontAtlas = imguiFontAtlas;

        if (!WindowHook_t::Inst()->StartHook(keyCombinationCallback, toggleKeys, toggleKeysCount))
            return false;

        _WindowsHooked = true;

        BeginHook();
        TRY_HOOK_FUNCTION_OR_FAIL(IDXGISwapChainPresent);
        TRY_HOOK_FUNCTION_OR_FAIL(IDXGISwapChainResizeTarget);
        TRY_HOOK_FUNCTION_OR_FAIL(IDXGISwapChainResizeBuffers);
        TRY_HOOK_FUNCTION_OR_FAIL(ID3D12CommandQueueExecuteCommandLists);

        if (_IDXGISwapChain1Present1 != nullptr)
            TRY_HOOK_FUNCTION_OR_FAIL(IDXGISwapChain1Present1);

        if (_IDXGISwapChain3ResizeBuffers1 != nullptr)
            TRY_HOOK_FUNCTION_OR_FAIL(IDXGISwapChain3ResizeBuffers1);

        EndHook();

        INGAMEOVERLAY_INFO("Hooked DirectX 12");
        _Hooked = true;
    }
    return true;
}

void DX12Hook_t::HideAppInputs(bool hide)
{
    if (_HookState == OverlayHookState::Ready)
        WindowHook_t::Inst()->HideAppInputs(hide);
}

void DX12Hook_t::HideOverlayInputs(bool hide)
{
    if (_HookState == OverlayHookState::Ready)
        WindowHook_t::Inst()->HideOverlayInputs(hide);
}

bool DX12Hook_t::IsStarted()
{
    return _Hooked;
}

bool DX12Hook_t::_AllocShaderRessourceViewHeap()
{
    ID3D12DescriptorHeap *pHeap;
    D3D12_DESCRIPTOR_HEAP_DESC desc = {};
    desc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
    desc.NumDescriptors = ShaderResourceViewHeap_t::HeapSize;
    desc.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
    if (_Device->CreateDescriptorHeap(&desc, IID_PPV_ARGS(&pHeap)) != S_OK)
        return false;

    _ShaderResourceViewHeapDescriptors.emplace_back(pHeap);
    _ShaderResourceViewHeaps.emplace_back();
    return true;
}

DX12Hook_t::ShaderRessourceView_t DX12Hook_t::_GetFreeShaderRessourceViewFromHeap(uint32_t heapIndex)
{
    ShaderRessourceView_t result{};
    UINT inc = _Device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    auto& heap = _ShaderResourceViewHeaps[heapIndex];
    for (uint32_t usedIndex = 0; usedIndex < heap.HeapBitmap.size(); ++usedIndex)
    {
        if (!heap.HeapBitmap[usedIndex])
        {
            heap.HeapBitmap[usedIndex] = true;
            ++heap.UsedHeap;
            result.CpuHandle.ptr = _ShaderResourceViewHeapDescriptors[heapIndex].Heap->GetCPUDescriptorHandleForHeapStart().ptr + inc * usedIndex;
            result.GpuHandle.ptr = _ShaderResourceViewHeapDescriptors[heapIndex].Heap->GetGPUDescriptorHandleForHeapStart().ptr + inc * usedIndex;
            result.Id = MakeHeapId(heapIndex, usedIndex);
            break;
        }
    }

    return result;
}

DX12Hook_t::ShaderRessourceView_t DX12Hook_t::_GetFreeShaderRessourceView()
{
    for (uint32_t heapIndex = 0; heapIndex < _ShaderResourceViewHeaps.size(); ++heapIndex)
    {
        if (_ShaderResourceViewHeaps[heapIndex].UsedHeap != ShaderResourceViewHeap_t::HeapSize)
            return _GetFreeShaderRessourceViewFromHeap(heapIndex);
    }

    if (_AllocShaderRessourceViewHeap())
        return _GetFreeShaderRessourceViewFromHeap((uint32_t)_ShaderResourceViewHeaps.size()-1);

    return ShaderRessourceView_t{ 0, 0, ShaderRessourceView_t::InvalidId };
}

void DX12Hook_t::_ReleaseShaderRessourceView(uint32_t id)
{
    auto& heap = _ShaderResourceViewHeaps[GetHeapIndex(id)];
    if (!heap.HeapBitmap[GetHeapUsedIndex(id)])
        return;

    heap.HeapBitmap[GetHeapUsedIndex(id)] = false;
    --heap.UsedHeap;
}

uint32_t DX12Hook_t::_GetShaderRessourceViewId(D3D12_CPU_DESCRIPTOR_HANDLE cpuHandle)
{
    UINT inc = _Device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    for (uint32_t heapIndex = 0; heapIndex < _ShaderResourceViewHeapDescriptors.size(); ++heapIndex)
    {
        const SIZE_T heapStart = _ShaderResourceViewHeapDescriptors[heapIndex].Heap->GetCPUDescriptorHandleForHeapStart().ptr;
        if (cpuHandle.ptr >= heapStart && cpuHandle.ptr < heapStart + SIZE_T(inc) * ShaderResourceViewHeap_t::HeapSize)
            return MakeHeapId(heapIndex, static_cast<uint32_t>((cpuHandle.ptr - heapStart) / inc));
    }

    return ShaderRessourceView_t::InvalidId;
}

ID3D12CommandQueue* DX12Hook_t::_FindCommandQueueFromSwapChain(IDXGISwapChain* pSwapChain)
{
    constexpr int MaxRetries = 10;
    ID3D12CommandQueue* pCommandQueue = nullptr;
    ID3D12CommandQueue* pHookedCommandQueue = _CommandQueue;

    if (pHookedCommandQueue == nullptr)
        return nullptr;

    if (_CommandQueueOffset == 0)
    {
        for (size_t i = 0; i < 1024; ++i)
        {
            if (*reinterpret_cast<ID3D12CommandQueue**>(reinterpret_cast<uintptr_t>(pSwapChain) + i) == pHookedCommandQueue)
            {
                INGAMEOVERLAY_INFO("Found IDXGISwapChain::ppCommandQueue at offset {}.", i);
                _CommandQueueOffset = i;
                break;
            }
        }
    }

    if (_CommandQueueOffset != 0)
    {
        pCommandQueue = *reinterpret_cast<ID3D12CommandQueue**>(reinterpret_cast<uintptr_t>(pSwapChain) + _CommandQueueOffset);
    }
    else if (_CommandQueueOffsetRetries <= MaxRetries)
    {
        if (++_CommandQueueOffsetRetries >= MaxRetries)
        {
            INGAMEOVERLAY_INFO("Failed to find IDXGISwapChain::ppCommandQueue, fallback to ID3D12CommandQueue::ExecuteCommandLists");
        }
    }
    else
    {
        pCommandQueue = pHookedCommandQueue;
    }

    return pCommandQueue;
}

bool DX12Hook_t::_CreateRenderTargets(IDXGISwapChain* pSwapChain)
{
    IDXGISwapChain3* pSwapChain3 = nullptr;
    DXGI_SWAP_CHAIN_DESC sc_desc;

    // Happens when the functions have been hooked, but the DX hook is not setup yet.
    if (_Device == nullptr)
        return false;

    if (_FrameFence == nullptr)
    {
        if (_Device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&_FrameFence)) != S_OK)
            return false;

        _FrameFenceEvent = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        if (_FrameFenceEvent == nullptr)
        {
            SafeRelease(_FrameFence);
            return false;
        }
    }

    pSwapChain->QueryInterface(IID_PPV_ARGS(&pSwapChain3));
    if (pSwapChain3 == nullptr)
        return false;

    pSwapChain3->GetDesc(&sc_desc);

    UINT bufferCount = sc_desc.BufferCount;

    {
        D3D12_DESCRIPTOR_HEAP_DESC desc = {};
        desc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
        desc.NumDescriptors = bufferCount;
        desc.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_NONE;
        desc.NodeMask = 1;
        if (_Device->CreateDescriptorHeap(&desc, IID_PPV_ARGS(&_RenderTargetViewDescriptorHeap)) != S_OK)
        {
            pSwapChain3->Release();
            return false;
        }

        SIZE_T rtvDescriptorSize = _Device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);
        D3D12_CPU_DESCRIPTOR_HANDLE rtvHandle = _RenderTargetViewDescriptorHeap->GetCPUDescriptorHandleForHeapStart();

        _OverlayFrames.resize(bufferCount);
        for (UINT i = 0; i < bufferCount; ++i)
        {
            auto& frame = _OverlayFrames[i];

            if (_Device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&frame.CommandAllocator)) != S_OK || frame.CommandAllocator == nullptr)
            {
                _DestroyRenderTargets();
                pSwapChain3->Release();
                return false;
            }

            if (_Device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, frame.CommandAllocator, NULL, IID_PPV_ARGS(&frame.CommandList)) != S_OK ||
                frame.CommandList == nullptr || frame.CommandList->Close() != S_OK)
            {
                _DestroyRenderTargets();
                pSwapChain3->Release();
                return false;
            }

            if (pSwapChain3->GetBuffer(i, IID_PPV_ARGS(&frame.BackBuffer)) != S_OK || frame.BackBuffer == nullptr)
            {
                _DestroyRenderTargets();
                pSwapChain3->Release();
                return false;
            }

            _Device->CreateRenderTargetView(frame.BackBuffer, NULL, rtvHandle);
            // Back buffers are acquired again on each frame, holding them could keep the swapchain alive.
            SafeRelease(frame.BackBuffer);
            frame.RenderTarget = rtvHandle;
            rtvHandle.ptr += rtvDescriptorSize;
        }
    }

    pSwapChain3->Release();

    return true;
}

void DX12Hook_t::_DestroyRenderTargets()
{
    // The frames command allocators and lists may still be used by the GPU.
    if (_FrameFence != nullptr)
    {
        for (auto& frame : _OverlayFrames)
            _WaitForFrame(frame);
    }

    _OverlayFrames.clear();
    SafeRelease(_RenderTargetViewDescriptorHeap);
    SafeRelease(_FrameFence);
    if (_FrameFenceEvent != NULL)
    {
        CloseHandle(_FrameFenceEvent);
        _FrameFenceEvent = NULL;
    }
    _FrameFenceValue = 0;
}

void DX12Hook_t::_WaitForFrame(DX12Frame_t& frame)
{
    if (frame.FenceValue == 0 || _FrameFence->GetCompletedValue() >= frame.FenceValue)
        return;

    if (SUCCEEDED(_FrameFence->SetEventOnCompletion(frame.FenceValue, _FrameFenceEvent)))
        WaitForSingleObject(_FrameFenceEvent, INFINITE);
}

bool DX12Hook_t::_ConfirmDeviceLost(HRESULT result, bool checkDeviceHealth)
{
    if (_DeviceLost)
        return true;
    if (result == DXGI_ERROR_DEVICE_REMOVED || result == DXGI_ERROR_DEVICE_RESET ||
        result == DXGI_ERROR_DEVICE_HUNG ||
        (checkDeviceHealth && _Device != nullptr && FAILED(_Device->GetDeviceRemovedReason())))
    {
        _DeviceLost = true;
        INGAMEOVERLAY_WARN("DirectX 12 device lost (HRESULT 0x{:08X}).", static_cast<unsigned int>(result));
        return true;
    }
    return false;
}

bool DX12Hook_t::_ConfirmDeviceLostForSwapChain(IDXGISwapChain* swapChain, HRESULT result)
{
    if (_Device == nullptr || SUCCEEDED(result))
        return false;

    ID3D12Device* presentingDevice = nullptr;
    if (FAILED(swapChain->GetDevice(IID_PPV_ARGS(&presentingDevice))) || presentingDevice == nullptr)
        return false;

    const bool isActiveDevice = presentingDevice == _Device || _SwapChain == swapChain;
    presentingDevice->Release();
    return isActiveDevice && _ConfirmDeviceLost(result, true);
}

bool DX12Hook_t::_CreateImageObjects()
{
    HRESULT hr;

    D3D12_COMMAND_QUEUE_DESC queueDesc = {};
    queueDesc.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
    queueDesc.Flags = D3D12_COMMAND_QUEUE_FLAG_NONE;
    queueDesc.NodeMask = 1;

    hr = _Device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&_ImageFence));
    if (!SUCCEEDED(hr))
        goto on_fail;

    hr = _Device->CreateCommandQueue(&queueDesc, IID_PPV_ARGS(&_ImageCommandQueue));
    if (!SUCCEEDED(hr))
        goto on_fail;
    
    hr = _Device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&_ImageCommandAllocator));
    if (!SUCCEEDED(hr))
        goto on_fail;
    
    hr = _Device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, _ImageCommandAllocator, NULL, IID_PPV_ARGS(&_ImageCommandList));
    if (!SUCCEEDED(hr))
        goto on_fail;

    return true;

on_fail:
    _DestroyImageObjects();

    return false;
}

void DX12Hook_t::_DestroyImageObjects()
{
    SafeRelease(_ImageCommandList);
    SafeRelease(_ImageCommandAllocator);
    SafeRelease(_ImageCommandQueue);
    SafeRelease(_ImageFence);
}

bool DX12Hook_t::_CreateScreenshotObjects()
{
    if (_ScreenshotCommandAllocator != nullptr)
        return true;

    HRESULT hr;

    _ScreenshotEvent = CreateEventW(0, 0, 0, 0);
    if (_ScreenshotEvent == NULL)
        goto on_fail;

    // Create a command allocator
    hr = _Device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&_ScreenshotCommandAllocator));
    if (FAILED(hr) || _ScreenshotCommandAllocator == nullptr)
        goto on_fail;

    // Spin up a new command list
    hr = _Device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, _ScreenshotCommandAllocator, nullptr, IID_PPV_ARGS(&_ScreenshotCommandList));
    if (FAILED(hr) || _ScreenshotCommandList == nullptr)
        goto on_fail;

    // Create a fence    
    hr = _Device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&_ScreenshotFence));
    if (FAILED(hr) || _ScreenshotFence == nullptr)
        goto on_fail;

    return true;

on_fail:
    _DestroyScreenshotObjects();

    return false;
}

void DX12Hook_t::_DestroyScreenshotObjects()
{
    if (_ScreenshotDeviceLost)
    {
        SafeRelease(_PendingScreenshot.Staging);
        SafeRelease(_PendingScreenshot.BackBuffer);
        SafeRelease(_PendingScreenshot.CommandQueue);
        _PendingScreenshot = {};
        if (_ScreenshotEvent != NULL)
        {
            CloseHandle(_ScreenshotEvent);
            _ScreenshotEvent = NULL;
        }
        SafeRelease(_ScreenshotFence);
        SafeRelease(_ScreenshotCommandList);
        SafeRelease(_ScreenshotCommandAllocator);
        _ScreenshotQueueFailed = false;
        _ScreenshotDeviceLost = false;
        return;
    }
    if (_PendingScreenshot.Submitted)
    {
        // Without a completed fence (including the 250 ms removal wait), D3D12
        // gives us no safe point to release these references. In particular,
        // retaining BackBuffer can delay swapchain destruction if no later
        // Present occurs; releasing it here could invalidate in-flight GPU work.
        static RetainedScreenshotBatch_t* retainedBatches = nullptr;
        auto* retained = new (std::nothrow) RetainedScreenshotBatch_t{};
        if (retained != nullptr)
        {
            retained->Pending = _PendingScreenshot;
            retained->Fence = _ScreenshotFence;
            retained->Allocator = _ScreenshotCommandAllocator;
            retained->CommandList = _ScreenshotCommandList;
            retained->Event = _ScreenshotEvent;
            retained->Next = retainedBatches;
            retainedBatches = retained;
        }
        // If allocation fails, intentionally leak the COM references by dropping
        // our raw pointers; releasing them could free objects still used by the GPU.
        _PendingScreenshot = {};
        _ScreenshotFence = nullptr;
        _ScreenshotCommandAllocator = nullptr;
        _ScreenshotCommandList = nullptr;
        _ScreenshotEvent = nullptr;
        _ScreenshotQueueFailed = false;
        return;
    }
    if (_ScreenshotEvent != NULL)
    {
        CloseHandle(_ScreenshotEvent);
        _ScreenshotEvent = NULL;
    }
    SafeRelease(_ScreenshotFence);
    SafeRelease(_ScreenshotCommandList);
    SafeRelease(_ScreenshotCommandAllocator);
    _ScreenshotQueueFailed = false;
}

bool DX12Hook_t::_PollScreenshot(bool waitForCompletion, DWORD timeout)
{
    if (!_PendingScreenshot.Submitted)
        return true;

    if (!_PendingScreenshot.Signaled || _ScreenshotFence == nullptr)
        return false;

    UINT64 completed = _ScreenshotFence->GetCompletedValue();
    if (completed == UINT64_MAX)
    {
        _ScreenshotQueueFailed = true;
        _ScreenshotDeviceLost = true;
        return false;
    }

    if (completed < _PendingScreenshot.FenceValue && waitForCompletion)
    {
        if (FAILED(_ScreenshotFence->SetEventOnCompletion(_PendingScreenshot.FenceValue, _ScreenshotEvent)) ||
            WaitForSingleObject(_ScreenshotEvent, timeout) != WAIT_OBJECT_0)
            return false;
        completed = _ScreenshotFence->GetCompletedValue();
    }
    if (completed == UINT64_MAX)
    {
        _ScreenshotQueueFailed = true;
        _ScreenshotDeviceLost = true;
        return false;
    }
    if (completed < _PendingScreenshot.FenceValue)
        return false;

    HRESULT hr = _ScreenshotCommandAllocator->Reset();
    if (SUCCEEDED(hr))
        hr = _ScreenshotCommandList->Reset(_ScreenshotCommandAllocator, nullptr);
    if (FAILED(hr))
    {
        _ScreenshotQueueFailed = true;
        SafeRelease(_PendingScreenshot.Staging);
        SafeRelease(_PendingScreenshot.BackBuffer);
        SafeRelease(_PendingScreenshot.CommandQueue);
        const auto requestId = _PendingScreenshot.RequestId;
        _PendingScreenshot = {};
        _SendScreenshotForRequest(requestId, nullptr);
        return true;
    }

    PendingScreenshot_t completedScreenshot = _PendingScreenshot;
    _PendingScreenshot = {};
    BYTE* mapped = nullptr;
    hr = completedScreenshot.Staging->Map(0, nullptr, reinterpret_cast<void**>(&mapped));
    if (SUCCEEDED(hr) && mapped != nullptr)
    {
        ScreenshotCallbackParameter_t screenshot{};
        screenshot.Width = completedScreenshot.Width;
        screenshot.Height = completedScreenshot.Height;
        screenshot.Pitch = completedScreenshot.Footprint.Footprint.RowPitch;
        screenshot.Data = mapped;
        screenshot.Format = RendererFormatToScreenshotFormat(completedScreenshot.Format);

        _SendScreenshotForRequest(completedScreenshot.RequestId, &screenshot);

        completedScreenshot.Staging->Unmap(0, nullptr);
    }
    else
    {
        _SendScreenshotForRequest(completedScreenshot.RequestId, nullptr);
    }

    SafeRelease(completedScreenshot.Staging);
    SafeRelease(completedScreenshot.BackBuffer);
    SafeRelease(completedScreenshot.CommandQueue);
    return true;
}

void DX12Hook_t::_ResetRenderState(OverlayHookState state)
{
    if (_HookState == state)
        return;
    
    _HookState = state;
    _OverlayHookReady(state);

    switch (state)
    {
        case OverlayHookState::Removing:
            if (_ImageUploadBatchState.HasResources())
            {
                const UINT64 completedValue = _PendingImageFenceValid && _ImageFence != nullptr
                    ? _ImageFence->GetCompletedValue()
                    : UINT64_MAX;
                if (!_PendingImageFenceValid || completedValue == UINT64_MAX || completedValue < _PendingImageFenceValue)
                {
                    RetainAbandonedDX12Upload(
                        _ImageUploadBatchState.Resources(),
                        _PendingImageUploadBuffer,
                        _ImageCommandQueue,
                        _ImageCommandAllocator,
                        _ImageCommandList,
                        _ImageFence);
                }
                else
                {
                    SafeRelease(_PendingImageUploadBuffer);
                }
                _ImageUploadBatchState.ClearResources();
                _PendingImageFenceValue = 0;
                _PendingImageFenceValid = false;
            }
            _ImageUploadBatchState.Reset();
            _PollScreenshot(true, 250);
            if (_SwapChainNotifier != nullptr)
            {
                // The swapchain is still alive (resize failure, hook removal), stop watching it.
                _SwapChainNotifier->Detach();
                _SwapChain->SetPrivateDataInterface(GetComDestructionNotifierGuid(), nullptr);
                _SwapChainNotifier = nullptr;
                _SwapChain = nullptr;
            }

            ImGui_ImplDX12_Shutdown();
            WindowHook_t::Inst()->ResetRenderState(state);
            if (_ImGuiContextOwned)
            {
                ImGui::DestroyContext();
                _ImGuiContextOwned = false;
            }

            _ImageResources.clear();
            _ImageResourcesToLoad.clear();
            _ImageResourcesToRelease.clear();
            _DestroyImageObjects();
            _DestroyScreenshotObjects();
            _ShaderResourceViewHeaps.clear();
            _ShaderResourceViewHeapDescriptors.clear();

            _DestroyRenderTargets();

            SafeRelease(_Device);
            _CommandQueueOffset = 0;
            _CommandQueueOffsetRetries = 0;
            _CommandQueue = nullptr;
            break;

        case OverlayHookState::Reset:
            _PollScreenshot(true, 250);
            _DestroyRenderTargets();

    }
}

bool DX12Hook_t::_IsSwapChain(IUnknown* pSwapChain) const
{
    if (pSwapChain == nullptr || _SwapChain == nullptr)
        return false;

    IUnknown* swapChainIdentity = nullptr;
    IUnknown* overlaySwapChainIdentity = nullptr;
    const HRESULT swapChainResult = pSwapChain->QueryInterface(IID_PPV_ARGS(&swapChainIdentity));
    const HRESULT overlaySwapChainResult = _SwapChain->QueryInterface(IID_PPV_ARGS(&overlaySwapChainIdentity));
    const bool isSameSwapChain = SUCCEEDED(swapChainResult)
        && SUCCEEDED(overlaySwapChainResult)
        && swapChainIdentity == overlaySwapChainIdentity;

    SafeRelease(swapChainIdentity);
    SafeRelease(overlaySwapChainIdentity);

    return isSameSwapChain;
}

// Try to make this function and overlay's proc as short as possible or it might affect game's fps.
void DX12Hook_t::_PrepareForOverlay(IDXGISwapChain* pSwapChain, ID3D12CommandQueue* pCommandQueue, UINT flags)
{
    if (flags & DXGI_PRESENT_TEST)
        return;

    IDXGISwapChain3* pSwapChain3 = nullptr;
    DXGI_SWAP_CHAIN_DESC sc_desc;
    pSwapChain->QueryInterface(IID_PPV_ARGS(&pSwapChain3));
    if (pSwapChain3 == nullptr)
        return;

    pSwapChain3->GetDesc(&sc_desc);

    _PollScreenshot(false, 0);

    if(_HookState == OverlayHookState::Removing)
    {
        UINT bufferIndex = pSwapChain3->GetCurrentBackBufferIndex();
        ID3D12Device* candidateDevice = nullptr;
        if (FAILED(pSwapChain3->GetDevice(IID_PPV_ARGS(&candidateDevice))) || candidateDevice == nullptr)
        {
            pSwapChain3->Release();
            return;
        }
        if (FAILED(candidateDevice->GetDeviceRemovedReason()))
        {
            _DeviceLost = true;
            candidateDevice->Release();
            pSwapChain3->Release();
            return;
        }
        SafeRelease(_Device);
        _Device = candidateDevice;
        _DeviceLost = false;
        _WaitFailureUnsafe = false;

        bool contextCreated = false;
        bool backendInitialized = false;
        auto cleanupInitialization = [&]()
        {
            if (backendInitialized)
            {
                ImGui_ImplDX12_Shutdown();
                backendInitialized = false;
            }
            if (contextCreated)
            {
                ImGui::DestroyContext();
                contextCreated = false;
                _ImGuiContextOwned = false;
            }
            _DestroyImageObjects();
            _DestroyScreenshotObjects();
            _DestroyRenderTargets();
            _ShaderResourceViewHeaps.clear();
            _ShaderResourceViewHeapDescriptors.clear();
            SafeRelease(_Device);
        };

        if (!_AllocShaderRessourceViewHeap())
        {
            cleanupInitialization();
            pSwapChain3->Release();
            return;
        }

        if (!_CreateRenderTargets(pSwapChain))
        {
            cleanupInitialization();
            pSwapChain3->Release();
            return;
        }

        if (!_CreateImageObjects())
        {
            cleanupInitialization();
            pSwapChain3->Release();
            return;
        }

        if (ImGui::GetCurrentContext() == nullptr)
        {
            ImGui::CreateContext(reinterpret_cast<ImFontAtlas*>(_ImGuiFontAtlas));
            contextCreated = true;
            _ImGuiContextOwned = true;
        }

        if (!WindowHook_t::Inst()->SetInitialWindowSize(NativeWindow_t{ sc_desc.OutputWindow }))
        {
            cleanupInitialization();
            pSwapChain3->Release();
            return;
        }

        ImGui_ImplDX12_InitInfo initInfo{};
        initInfo.CommandQueue = pCommandQueue;
        initInfo.Device = _Device;
        initInfo.NumFramesInFlight = sc_desc.BufferCount;
        initInfo.RTVFormat = sc_desc.BufferDesc.Format;
        initInfo.DSVFormat = DXGI_FORMAT_UNKNOWN;
        initInfo.handleIncrement = _Device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
        initInfo.UserData = this;
        initInfo.SrvDescriptorAllocFn = [](ImGui_ImplDX12_InitInfo* info, D3D12_CPU_DESCRIPTOR_HANDLE* out_cpu_desc_handle, D3D12_GPU_DESCRIPTOR_HANDLE* out_gpu_desc_handle)
        {
            auto* _this = reinterpret_cast<DX12Hook_t*>(info->UserData);
            auto shaderResource = _this->_GetFreeShaderRessourceView();
            *out_cpu_desc_handle = shaderResource.CpuHandle;
            *out_gpu_desc_handle = shaderResource.GpuHandle;
        };
        initInfo.SrvDescriptorFreeFn = [](ImGui_ImplDX12_InitInfo* info, D3D12_CPU_DESCRIPTOR_HANDLE cpu_desc_handle, D3D12_GPU_DESCRIPTOR_HANDLE gpu_desc_handle)
        {
            // ImGui allocates one descriptor per texture, find the slot from the handle it gives back.
            auto* _this = reinterpret_cast<DX12Hook_t*>(info->UserData);
            auto id = _this->_GetShaderRessourceViewId(cpu_desc_handle);
            if (id != ShaderRessourceView_t::InvalidId)
                _this->_ReleaseShaderRessourceView(id);
        };

        backendInitialized = ImGui_ImplDX12_Init(&initInfo);
        if (!backendInitialized)
        {
            cleanupInitialization();
            pSwapChain3->Release();
            return;
        }

        if (!ImGui_ImplDX12_CreateDeviceObjects())
        {
            cleanupInitialization();
            pSwapChain3->Release();
            return;
        }

        // Tie the overlay lifetime to the swapchain instead of guessing the device reference count.
        auto* notifier = new ComDestructionNotifier_t(&DX12Hook_t::_OnSwapChainDestroyed, this);
        if (SUCCEEDED(pSwapChain->SetPrivateDataInterface(GetComDestructionNotifierGuid(), notifier)))
        {
            _SwapChain = pSwapChain;
            _SwapChainNotifier = notifier;
        }
        else
        {
            INGAMEOVERLAY_WARN("Failed to watch the DirectX 12 swapchain destruction.");
            notifier->Detach();
        }
        notifier->Release();

        _ResetRenderState(OverlayHookState::Ready);
    }

    if (ImGui_ImplDX12_NewFrame() && WindowHook_t::Inst()->PrepareForOverlay(NativeWindow_t{ sc_desc.OutputWindow }))
    {
        const UINT bufferIndex = pSwapChain3->GetCurrentBackBufferIndex();
        auto& frame = _OverlayFrames[bufferIndex];
        if (FAILED(pSwapChain3->GetBuffer(bufferIndex, IID_PPV_ARGS(&frame.BackBuffer))))
        {
            pSwapChain3->Release();
            return;
        }

        auto screenshotType = _ScreenshotType();
        if (screenshotType == ScreenshotType_t::BeforeOverlay && !_PendingScreenshot.Submitted && !_ScreenshotQueueFailed)
            _HandleScreenshot(frame, pCommandQueue);

        if (_ImGuiFontAtlas != nullptr)
        {
            const bool has_textures = (ImGui::GetIO().BackendFlags & ImGuiBackendFlags_RendererHasTextures) != 0;
            ImFontAtlasUpdateNewFrame(reinterpret_cast<ImFontAtlas*>(_ImGuiFontAtlas), ImGui::GetFrameCount(), has_textures);
        }

        ++_CurrentFrame;
        ImGui::NewFrame();

        _OverlayProc();

        _LoadResources();
        _ReleaseResources();

        D3D12_RESOURCE_BARRIER barrier = {};
        barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        barrier.Flags = D3D12_RESOURCE_BARRIER_FLAG_NONE;
        barrier.Transition.pResource = frame.BackBuffer;
        barrier.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
        barrier.Transition.StateBefore = D3D12_RESOURCE_STATE_PRESENT;
        barrier.Transition.StateAfter = D3D12_RESOURCE_STATE_RENDER_TARGET;

        // The allocator can only be reset once the GPU finished the previous overlay frame using it,
        // the application presenting faster than the GPU must not make us overwrite commands in flight.
        _WaitForFrame(frame);
        frame.CommandAllocator->Reset();
        frame.CommandList->Reset(frame.CommandAllocator, NULL);
        frame.CommandList->ResourceBarrier(1, &barrier);
        frame.CommandList->OMSetRenderTargets(1, &frame.RenderTarget, FALSE, NULL);

        ImGui::Render();
        ImGui_ImplDX12_RenderDrawData(ImGui::GetDrawData(), frame.CommandList, &_ShaderResourceViewHeapDescriptors[0].Heap, (int)_ShaderResourceViewHeapDescriptors.size(), ShaderResourceViewHeap_t::HeapSize);

        barrier.Transition.StateBefore = D3D12_RESOURCE_STATE_RENDER_TARGET;
        barrier.Transition.StateAfter = D3D12_RESOURCE_STATE_PRESENT;
        frame.CommandList->ResourceBarrier(1, &barrier);
        frame.CommandList->Close();

        pCommandQueue->ExecuteCommandLists(1, (ID3D12CommandList* const*)&frame.CommandList);
        if (SUCCEEDED(pCommandQueue->Signal(_FrameFence, ++_FrameFenceValue)))
            frame.FenceValue = _FrameFenceValue;

        if (screenshotType == ScreenshotType_t::AfterOverlay && !_PendingScreenshot.Submitted && !_ScreenshotQueueFailed)
            _HandleScreenshot(frame, pCommandQueue);

        SafeRelease(frame.BackBuffer);
    }

    pSwapChain3->Release();
}

void DX12Hook_t::_LoadResources()
{
    HRESULT hr;

    if (_ImageUploadBatchState.HasResources())
    {
        if (_ImageUploadBatchState.GetStatus() == RendererUploadBatchState_t<RendererTexture_t>::Status_e::Failed)
            return;
        if (!_PendingImageFenceValid || _ImageFence == nullptr)
        {
            _ImageUploadBatchState.Fail();
            return;
        }

        const UINT64 completedValue = _ImageFence->GetCompletedValue();
        if (!_ImageUploadBatchState.Poll(completedValue >= _PendingImageFenceValue, completedValue == UINT64_MAX))
        {
            if (_ImageUploadBatchState.GetStatus() == RendererUploadBatchState_t<RendererTexture_t>::Status_e::Failed)
            {
                for (auto& resource : _ImageUploadBatchState.Resources())
                    resource->LoadStatus = RendererTextureStatus_e::Failed;
            }
            return;
        }

        for (auto& resource : _ImageUploadBatchState.Resources())
            resource->LoadStatus = RendererTextureStatus_e::Loaded;
        SafeRelease(_PendingImageUploadBuffer);
        _ImageUploadBatchState.ClearResources();
        _PendingImageFenceValue = 0;
        _PendingImageFenceValid = false;
        hr = _ImageCommandAllocator->Reset();
        if (FAILED(hr))
        {
            _ImageUploadBatchState.Fail();
            INGAMEOVERLAY_ERROR("Failed to reset the DirectX 12 image command allocator: {}", static_cast<long>(hr));
            return;
        }
        hr = _ImageCommandList->Reset(_ImageCommandAllocator, nullptr);
        if (FAILED(hr))
        {
            _ImageUploadBatchState.Fail();
            INGAMEOVERLAY_ERROR("Failed to reset the DirectX 12 image command list: {}", static_cast<long>(hr));
            return;
        }

        _ImageUploadBatchState.Reset();
    }

    if (!_ImageUploadBatchState.CanSubmit() || _ImageResourcesToLoad.empty())
        return;

    D3D12_HEAP_PROPERTIES defaultProps{};
    defaultProps.Type = D3D12_HEAP_TYPE_DEFAULT;

    D3D12_HEAP_PROPERTIES uploadProps{};
    uploadProps.Type = D3D12_HEAP_TYPE_UPLOAD;
    uploadProps.CPUPageProperty = D3D12_CPU_PAGE_PROPERTY_UNKNOWN;
    uploadProps.MemoryPoolPreference = D3D12_MEMORY_POOL_UNKNOWN;

    struct ValidTexture_t
    {
        std::shared_ptr<DX12Texture_t> Resource;
        const void* Data;
        uint32_t Width;
        uint32_t Height;
    };

    std::vector<ValidTexture_t> validResources;

    const auto loadParameterCount = _ImageResourcesToLoad.size() > _BatchSize ? _BatchSize : _ImageResourcesToLoad.size();

    for (size_t i = 0; i < loadParameterCount; ++i)
    {
        auto& param = _ImageResourcesToLoad[i];
        auto r = param.Resource.lock();
        if (!r) continue;
        if (param.Data == nullptr || param.Width == 0 || param.Height == 0)
        {
            r->LoadStatus = RendererTextureStatus_e::Failed;
            continue;
        }

        validResources.push_back(ValidTexture_t{
            std::static_pointer_cast<DX12Texture_t>(r),
            param.Data,
            param.Width,
            param.Height
        });
    }

    if (!validResources.empty())
    {
        auto failBatch = [this, loadParameterCount]()
        {
            for (size_t i = 0; i < loadParameterCount; ++i)
            {
                auto resource = _ImageResourcesToLoad[i].Resource.lock();
                if (resource != nullptr)
                    resource->LoadStatus = RendererTextureStatus_e::Failed;
            }
            _ImageResourcesToLoad.erase(_ImageResourcesToLoad.begin(),
                _ImageResourcesToLoad.begin() + loadParameterCount);
        };

        UINT64 totalUploadSize = 0;
        std::vector<UINT> rowPitches;
        rowPitches.reserve(validResources.size());
        for (auto& tex : validResources)
        {
            const UINT64 rowBytes = static_cast<UINT64>(tex.Width) * 4;
            const UINT64 alignedPitch = (rowBytes + D3D12_TEXTURE_DATA_PITCH_ALIGNMENT - 1u) &
                ~(static_cast<UINT64>(D3D12_TEXTURE_DATA_PITCH_ALIGNMENT) - 1u);
            if (alignedPitch > (std::numeric_limits<UINT>::max)() ||
                static_cast<UINT64>(tex.Height) > ((std::numeric_limits<UINT64>::max)() - totalUploadSize) / alignedPitch)
            {
                failBatch();
                return;
            }
            const UINT pitch = static_cast<UINT>(alignedPitch);
            rowPitches.push_back(pitch);
            totalUploadSize += static_cast<UINT64>(tex.Height) * pitch;
        }

        D3D12_RESOURCE_DESC uploadDesc{};
        uploadDesc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
        uploadDesc.Alignment = 0;
        uploadDesc.Width = totalUploadSize;
        uploadDesc.Height = 1;
        uploadDesc.DepthOrArraySize = 1;
        uploadDesc.MipLevels = 1;
        uploadDesc.Format = DXGI_FORMAT_UNKNOWN;
        uploadDesc.SampleDesc.Count = 1;
        uploadDesc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;

        ID3D12Resource* uploadBuffer = nullptr;
        hr = _Device->CreateCommittedResource(&uploadProps, D3D12_HEAP_FLAG_NONE, &uploadDesc,
            D3D12_RESOURCE_STATE_GENERIC_READ, nullptr, IID_PPV_ARGS(&uploadBuffer));
        if (FAILED(hr) || uploadBuffer == nullptr)
        {
            failBatch();
            return;
        }

        void* mapped = nullptr;
        D3D12_RANGE range{ 0, static_cast<SIZE_T>(totalUploadSize) };
        hr = uploadBuffer->Map(0, &range, &mapped);
        if (FAILED(hr) || mapped == nullptr)
        {
            SafeRelease(uploadBuffer);
            failBatch();
            return;
        }

        UINT64 offset = 0;
        std::vector<D3D12_TEXTURE_COPY_LOCATION> srcLocations;
        srcLocations.reserve(validResources.size());

        for (size_t i = 0; i < validResources.size(); ++i)
        {
            auto& tex = validResources[i];
            UINT pitch = rowPitches[i];

            for (uint32_t y = 0; y < tex.Height; ++y)
            {
                memcpy((uint8_t*)mapped + offset + y * pitch,
                    (const uint8_t*)tex.Data + y * tex.Width * 4,
                    tex.Width * 4);
            }

            D3D12_TEXTURE_COPY_LOCATION srcLoc{};
            srcLoc.pResource = uploadBuffer;
            srcLoc.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
            srcLoc.PlacedFootprint.Offset = offset;
            srcLoc.PlacedFootprint.Footprint.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
            srcLoc.PlacedFootprint.Footprint.Width = tex.Width;
            srcLoc.PlacedFootprint.Footprint.Height = tex.Height;
            srcLoc.PlacedFootprint.Footprint.Depth = 1;
            srcLoc.PlacedFootprint.Footprint.RowPitch = pitch;

            srcLocations.push_back(srcLoc);
            offset += tex.Height * pitch;
        }

        uploadBuffer->Unmap(0, &range);

        std::vector<ID3D12Resource*> createdTextures;
        createdTextures.reserve(validResources.size());

        for (size_t i = 0; i < validResources.size(); ++i)
        {
            auto& tex = validResources[i];

            D3D12_RESOURCE_DESC texDesc{};
            texDesc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
            texDesc.Width = tex.Width;
            texDesc.Height = tex.Height;
            texDesc.DepthOrArraySize = 1;
            texDesc.MipLevels = 1;
            texDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
            texDesc.SampleDesc.Count = 1;
            texDesc.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;

            ID3D12Resource* pTexture = nullptr;
            hr = _Device->CreateCommittedResource(&defaultProps, D3D12_HEAP_FLAG_NONE, &texDesc,
                D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&pTexture));
            if (FAILED(hr) || pTexture == nullptr)
            {
                if (SUCCEEDED(_ImageCommandList->Close()))
                {
                    if (FAILED(_ImageCommandAllocator->Reset()) ||
                        FAILED(_ImageCommandList->Reset(_ImageCommandAllocator, nullptr)))
                        _ImageUploadBatchState.Fail();
                }
                else
                {
                    _ImageUploadBatchState.Fail();
                }
                for (auto* createdTexture : createdTextures)
                    SafeRelease(createdTexture);
                SafeRelease(uploadBuffer);
                failBatch();
                return;
            }
            createdTextures.push_back(pTexture);

            D3D12_TEXTURE_COPY_LOCATION dstLoc{};
            dstLoc.pResource = pTexture;
            dstLoc.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
            dstLoc.SubresourceIndex = 0;

            _ImageCommandList->CopyTextureRegion(&dstLoc, 0, 0, 0, &srcLocations[i], nullptr);

            D3D12_RESOURCE_BARRIER barrier{};
            barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
            barrier.Transition.pResource = pTexture;
            barrier.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
            barrier.Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_DEST;
            barrier.Transition.StateAfter = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
            _ImageCommandList->ResourceBarrier(1, &barrier);

            D3D12_SHADER_RESOURCE_VIEW_DESC srvDesc{};
            srvDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
            srvDesc.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
            srvDesc.Texture2D.MipLevels = 1;
            srvDesc.Texture2D.MostDetailedMip = 0;
            srvDesc.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;

            _Device->CreateShaderResourceView(pTexture, &srvDesc, tex.Resource->CpuHandle);
        }

        hr = _ImageCommandList->Close();
        if (FAILED(hr))
        {
            _ImageUploadBatchState.Fail();
            for (auto* createdTexture : createdTextures)
                SafeRelease(createdTexture);
            SafeRelease(uploadBuffer);
            failBatch();
            return;
        }
        _ImageCommandQueue->ExecuteCommandLists(1, (ID3D12CommandList* const*)&_ImageCommandList);

        hr = _ImageCommandQueue->Signal(_ImageFence, ++_ImageFenceValue);
        if (FAILED(hr))
        {
            INGAMEOVERLAY_ERROR("Failed to signal the DirectX 12 image upload fence: {}", static_cast<long>(hr));
            for (size_t i = 0; i < validResources.size(); ++i)
            {
                validResources[i].Resource->pTexture = createdTextures[i];
                validResources[i].Resource->LoadStatus = RendererTextureStatus_e::Failed;
                _ImageUploadBatchState.Retain(validResources[i].Resource);
            }
            _PendingImageUploadBuffer = uploadBuffer;
            uploadBuffer = nullptr;
            _PendingImageFenceValue = _ImageFenceValue;
            _PendingImageFenceValid = false;
            _ImageUploadBatchState.Submitted(false);
            failBatch();
            return;
        }
        // Completion is polled on later render frames. This keeps the render thread nonblocking
        // and the shared allocator/list unavailable until the queue has completed this batch.
        for (size_t i = 0; i < validResources.size(); ++i)
        {
            validResources[i].Resource->pTexture = createdTextures[i];
            _ImageUploadBatchState.Retain(validResources[i].Resource);
        }
        _PendingImageUploadBuffer = uploadBuffer;
        uploadBuffer = nullptr;
        _PendingImageFenceValue = _ImageFenceValue;
        _PendingImageFenceValid = true;
        _ImageUploadBatchState.Submitted(true);
        _ImageResourcesToLoad.erase(_ImageResourcesToLoad.begin(),
            _ImageResourcesToLoad.begin() + loadParameterCount);
        return;
    }

    _ImageResourcesToLoad.erase(_ImageResourcesToLoad.begin(),
        _ImageResourcesToLoad.begin() + loadParameterCount);
}

void DX12Hook_t::_ReleaseResources()
{
    if (_ImageResourcesToRelease.empty())
        return;

    for (auto it = _ImageResourcesToRelease.begin(); it != _ImageResourcesToRelease.end();)
    {
        auto texture = std::static_pointer_cast<DX12Texture_t>(it->Resource);
        if ((it->ReleaseFrame + _OverlayFrames.size()) < _CurrentFrame)
        {
            it = _ImageResourcesToRelease.erase(it);
        }
        else
        {
            ++it;
        }
    }
}

void DX12Hook_t::_HandleScreenshot(DX12Frame_t& frame, ID3D12CommandQueue* pCommandQueue)
{
    bool result = false;

    ID3D12Resource* pStaging = nullptr;

    D3D12_RESOURCE_DESC desc = frame.BackBuffer->GetDesc();

    D3D12_HEAP_PROPERTIES sourceHeapProperties{};
    D3D12_HEAP_PROPERTIES readBackHeapProperties{};

    D3D12_RESOURCE_DESC bufferDesc = {};
    D3D12_RESOURCE_BARRIER barrier = {};

    D3D12_TEXTURE_COPY_LOCATION copyDest{};
    D3D12_TEXTURE_COPY_LOCATION copySrc{};

    UINT64 totalSize = 0;
    D3D12_PLACED_SUBRESOURCE_FOOTPRINT layout = {};
    UINT numRows = 0;
    UINT64 rowSize = 0;

    BYTE* pMappedMemory = nullptr;
    ScreenshotCallbackParameter_t screenshot;

    HRESULT hr;
    const uint64_t requestId = _ScreenshotRequestId();

    if (pCommandQueue == nullptr || _PendingScreenshot.Submitted || _ScreenshotQueueFailed)
        return;

    ID3D12Device* queueDevice = nullptr;
    hr = pCommandQueue->GetDevice(IID_PPV_ARGS(&queueDevice));
    IUnknown* queueIdentity = nullptr;
    IUnknown* deviceIdentity = nullptr;
    if (SUCCEEDED(hr) && queueDevice != nullptr)
        hr = queueDevice->QueryInterface(IID_PPV_ARGS(&queueIdentity));
    if (SUCCEEDED(hr) && _Device != nullptr)
        hr = _Device->QueryInterface(IID_PPV_ARGS(&deviceIdentity));
    const bool sameDevice = SUCCEEDED(hr) && queueIdentity != nullptr && deviceIdentity != nullptr && queueIdentity == deviceIdentity;
    SafeRelease(queueIdentity);
    SafeRelease(deviceIdentity);
    if (FAILED(hr) || queueDevice == nullptr || !sameDevice)
    {
        SafeRelease(queueDevice);
        _SendScreenshotForRequest(requestId, nullptr);
        return;
    }
    queueDevice->Release();

    _Device->GetCopyableFootprints(&desc, 0, 1, 0, &layout, &numRows, &rowSize, &totalSize);

    hr = frame.BackBuffer->GetHeapProperties(&sourceHeapProperties, nullptr);

    // A resource on a READBACK heap is already CPU-readable.
    // Do not enter the GPU-copy path.
    if (SUCCEEDED(hr) && sourceHeapProperties.Type == D3D12_HEAP_TYPE_READBACK)
    {
        hr = frame.BackBuffer->Map(0, nullptr, reinterpret_cast<void**>(&pMappedMemory));

        if (FAILED(hr) || pMappedMemory == nullptr)
            goto cleanup;

        screenshot.Width = desc.Width;
        screenshot.Height = desc.Height;
        screenshot.Pitch = layout.Footprint.RowPitch;
        screenshot.Data = reinterpret_cast<void*>(pMappedMemory);
        screenshot.Format = RendererFormatToScreenshotFormat(desc.Format);

        _SendScreenshotForRequest(requestId, &screenshot);

        frame.BackBuffer->Unmap(0, nullptr);

        result = true;
        goto cleanup;
    }

    // Create a command allocator
    if (!_CreateScreenshotObjects())
        goto cleanup;

    readBackHeapProperties.Type = D3D12_HEAP_TYPE_READBACK;

    // Readback resources must be buffers
    bufferDesc.DepthOrArraySize = 1;
    bufferDesc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    bufferDesc.Flags = D3D12_RESOURCE_FLAG_NONE;
    bufferDesc.Format = DXGI_FORMAT_UNKNOWN;
    bufferDesc.Height = 1;
    bufferDesc.Width = layout.Footprint.RowPitch * desc.Height;
    bufferDesc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    bufferDesc.MipLevels = 1;
    bufferDesc.SampleDesc.Count = 1;

    barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    barrier.Flags = D3D12_RESOURCE_BARRIER_FLAG_NONE;
    barrier.Transition.pResource = frame.BackBuffer;
    barrier.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;

    // Create the staging buffer
    hr = _Device->CreateCommittedResource(&readBackHeapProperties, D3D12_HEAP_FLAG_NONE, &bufferDesc, D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&pStaging));

    if (FAILED(hr) || pStaging == nullptr)
        goto cleanup;

    // Transition the back buffer to COPY_SOURCE.
    // Transition the resource if necessary
    barrier.Transition.StateBefore = D3D12_RESOURCE_STATE_PRESENT;
    barrier.Transition.StateAfter = D3D12_RESOURCE_STATE_COPY_SOURCE;
    _ScreenshotCommandList->ResourceBarrier(1, &barrier);

    copyDest.pResource = pStaging;
    copyDest.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
    copyDest.PlacedFootprint.Footprint.Width = static_cast<UINT>(desc.Width);
    copyDest.PlacedFootprint.Footprint.Height = desc.Height;
    copyDest.PlacedFootprint.Footprint.Depth = 1;
    copyDest.PlacedFootprint.Footprint.RowPitch = static_cast<UINT>(layout.Footprint.RowPitch);
    copyDest.PlacedFootprint.Footprint.Format = desc.Format;

    copySrc.pResource = frame.BackBuffer;
    copySrc.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    copySrc.SubresourceIndex = 0;

    // Copy the texture into the readback buffer.
    _ScreenshotCommandList->CopyTextureRegion(&copyDest, 0, 0, 0, &copySrc, nullptr);

    // Restore the back buffer state.
    barrier.Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_SOURCE;
    barrier.Transition.StateAfter = D3D12_RESOURCE_STATE_PRESENT;
    _ScreenshotCommandList->ResourceBarrier(1, &barrier);

    hr = _ScreenshotCommandList->Close();
    if (FAILED(hr))
    {
        _ScreenshotQueueFailed = true;
        goto cleanup;
    }

    pCommandQueue->AddRef();
    frame.BackBuffer->AddRef();
    _PendingScreenshot.Staging = pStaging;
    pStaging = nullptr;
    _PendingScreenshot.BackBuffer = frame.BackBuffer;
    _PendingScreenshot.CommandQueue = pCommandQueue;
    _PendingScreenshot.Width = static_cast<UINT>(desc.Width);
    _PendingScreenshot.Height = desc.Height;
    _PendingScreenshot.Format = desc.Format;
    _PendingScreenshot.Footprint = layout;
    _PendingScreenshot.Type = _ScreenshotType();
    _PendingScreenshot.RequestId = requestId;

    pCommandQueue->ExecuteCommandLists(1, reinterpret_cast<ID3D12CommandList* const*>(&_ScreenshotCommandList));
    _PendingScreenshot.Submitted = true;

    // Signal the fence
    hr = pCommandQueue->Signal(_ScreenshotFence, ++_ScreenshotFenceValue);
    if (FAILED(hr))
    {
        _ScreenshotQueueFailed = true;
        goto cleanup;
    }
    _PendingScreenshot.FenceValue = _ScreenshotFenceValue;
    _PendingScreenshot.Signaled = true;
    result = true;

cleanup:

    if (pMappedMemory != nullptr && pStaging != nullptr)
        pStaging->Unmap(0, nullptr);

    SafeRelease(pStaging);

    if (!result)
        _SendScreenshotForRequest(requestId, nullptr);
}

void DX12Hook_t::_OnSwapChainDestroyed(void* userData)
{
    auto* inst = reinterpret_cast<DX12Hook_t*>(userData);
    INGAMEOVERLAY_INFO("DirectX 12 swapchain destroyed, removing the overlay.");

    // The swapchain is being destroyed, it must not be used anymore.
    inst->_SwapChainNotifier = nullptr;
    inst->_SwapChain = nullptr;
    inst->_ResetRenderState(OverlayHookState::Removing);
}

HRESULT STDMETHODCALLTYPE DX12Hook_t::_MyIDXGISwapChainPresent(IDXGISwapChain *_this, UINT SyncInterval, UINT Flags)
{
    INGAMEOVERLAY_INFO("IDXGISwapChain::Present");
    auto inst = DX12Hook_t::Inst();

    if (inst->_SwapChain != nullptr && !inst->_IsSwapChain(_this))
        return (_this->*inst->_IDXGISwapChainPresent)(SyncInterval, Flags);
    if (inst->_SwapChain == nullptr && inst->_HookState != OverlayHookState::Removing)
        return (_this->*inst->_IDXGISwapChainPresent)(SyncInterval, Flags);

    ID3D12CommandQueue* pCommandQueue = inst->_FindCommandQueueFromSwapChain(_this);
    if (pCommandQueue != nullptr && !inst->_WaitFailureUnsafe)
        inst->_PrepareForOverlay(_this, pCommandQueue, Flags);

    HRESULT result = (_this->*inst->_IDXGISwapChainPresent)(SyncInterval, Flags);
    if (inst->_ConfirmDeviceLostForSwapChain(_this, result))
        inst->_ResetRenderState(OverlayHookState::Removing);
    return result;
}

HRESULT STDMETHODCALLTYPE DX12Hook_t::_MyIDXGISwapChainResizeBuffers(IDXGISwapChain* _this, UINT BufferCount, UINT Width, UINT Height, DXGI_FORMAT NewFormat, UINT SwapChainFlags)
{
    INGAMEOVERLAY_INFO("IDXGISwapChain::ResizeBuffers");
    auto inst = DX12Hook_t::Inst();
    if (!inst->_IsSwapChain(_this))
        return (_this->*inst->_IDXGISwapChainResizeBuffers)(BufferCount, Width, Height, NewFormat, SwapChainFlags);

    auto createRenderTargets = false;

    if (inst->_Device != nullptr && inst->_HookState != OverlayHookState::Removing)
    {
        createRenderTargets = true;
        inst->_ResetRenderState(OverlayHookState::Reset);
    }
    auto r = (_this->*inst->_IDXGISwapChainResizeBuffers)(BufferCount, Width, Height, NewFormat, SwapChainFlags);
    if (inst->_ConfirmDeviceLostForSwapChain(_this, r))
    {
        inst->_ResetRenderState(OverlayHookState::Removing);
        return r;
    }
    if (createRenderTargets)
    {
        inst->_ResetRenderState(inst->_CreateRenderTargets(_this)
            ? OverlayHookState::Ready
            : OverlayHookState::Removing);
    }

    return r;
}

HRESULT STDMETHODCALLTYPE DX12Hook_t::_MyIDXGISwapChainResizeTarget(IDXGISwapChain* _this, const DXGI_MODE_DESC* pNewTargetParameters)
{
    INGAMEOVERLAY_INFO("IDXGISwapChain::ResizeTarget");
    auto inst = DX12Hook_t::Inst();
    if (!inst->_IsSwapChain(_this))
        return (_this->*inst->_IDXGISwapChainResizeTarget)(pNewTargetParameters);

    auto createRenderTargets = false;

    if (inst->_Device != nullptr && inst->_HookState != OverlayHookState::Removing)
    {
        createRenderTargets = true;
        inst->_ResetRenderState(OverlayHookState::Reset);
    }
    auto r = (_this->*inst->_IDXGISwapChainResizeTarget)(pNewTargetParameters);
    if (inst->_ConfirmDeviceLostForSwapChain(_this, r))
    {
        inst->_ResetRenderState(OverlayHookState::Removing);
        return r;
    }
    if (createRenderTargets)
    {
        inst->_ResetRenderState(inst->_CreateRenderTargets(_this)
            ? OverlayHookState::Ready
            : OverlayHookState::Removing);
    }

    return r;
}

HRESULT STDMETHODCALLTYPE DX12Hook_t::_MyIDXGISwapChain1Present1(IDXGISwapChain1* _this, UINT SyncInterval, UINT Flags, const DXGI_PRESENT_PARAMETERS* pPresentParameters)
{
    INGAMEOVERLAY_INFO("IDXGISwapChain1::Present1");
    auto inst = DX12Hook_t::Inst();

    if (inst->_SwapChain != nullptr && !inst->_IsSwapChain(_this))
        return (_this->*inst->_IDXGISwapChain1Present1)(SyncInterval, Flags, pPresentParameters);
    if (inst->_SwapChain == nullptr && inst->_HookState != OverlayHookState::Removing)
        return (_this->*inst->_IDXGISwapChain1Present1)(SyncInterval, Flags, pPresentParameters);
    
    ID3D12CommandQueue* pCommandQueue = inst->_FindCommandQueueFromSwapChain(_this);
    if (pCommandQueue != nullptr && !inst->_WaitFailureUnsafe)
        inst->_PrepareForOverlay(_this, pCommandQueue, Flags);

    HRESULT result = (_this->*inst->_IDXGISwapChain1Present1)(SyncInterval, Flags, pPresentParameters);
    if (inst->_ConfirmDeviceLostForSwapChain(_this, result))
        inst->_ResetRenderState(OverlayHookState::Removing);
    return result;
}

HRESULT STDMETHODCALLTYPE DX12Hook_t::_MyIDXGISwapChain3ResizeBuffers1(IDXGISwapChain3* _this, UINT BufferCount, UINT Width, UINT Height, DXGI_FORMAT Format, UINT SwapChainFlags, const UINT* pCreationNodeMask, IUnknown* const* ppPresentQueue)
{
    INGAMEOVERLAY_INFO("IDXGISwapChain3::ResizeBuffers1");
    auto inst = DX12Hook_t::Inst();
    if (!inst->_IsSwapChain(_this))
        return (_this->*inst->_IDXGISwapChain3ResizeBuffers1)(BufferCount, Width, Height, Format, SwapChainFlags, pCreationNodeMask, ppPresentQueue);

    auto createRenderTargets = false;

    if (inst->_Device != nullptr && inst->_HookState != OverlayHookState::Removing)
    {
        createRenderTargets = true;
        inst->_ResetRenderState(OverlayHookState::Reset);
    }
    auto r = (_this->*inst->_IDXGISwapChain3ResizeBuffers1)(BufferCount, Width, Height, Format, SwapChainFlags, pCreationNodeMask, ppPresentQueue);
    if (inst->_ConfirmDeviceLostForSwapChain(_this, r))
    {
        inst->_ResetRenderState(OverlayHookState::Removing);
        return r;
    }
    if (createRenderTargets)
    {
        inst->_ResetRenderState(inst->_CreateRenderTargets(_this)
            ? OverlayHookState::Ready
            : OverlayHookState::Removing);
    }

    return r;
}

void STDMETHODCALLTYPE DX12Hook_t::_MyID3D12CommandQueueExecuteCommandLists(ID3D12CommandQueue* _this, UINT NumCommandLists, ID3D12CommandList* const* ppCommandLists)
{
    INGAMEOVERLAY_INFO("ID3D12CommandQueue::ExecuteCommandLists");
    auto inst = DX12Hook_t::Inst();
    if (_this->GetDesc().Type == D3D12_COMMAND_LIST_TYPE_DIRECT)
        inst->_CommandQueue = _this;

    (_this->*inst->_ID3D12CommandQueueExecuteCommandLists)(NumCommandLists, ppCommandLists);
}

DX12Hook_t::DX12Hook_t():
    _Hooked(false),
    _WindowsHooked(false),
    _CommandQueueOffsetRetries(0),
    _CommandQueueOffset(0),
    _CommandQueue(nullptr),
    _Device(nullptr),
    _HookState(OverlayHookState::Removing),
    _DeviceLost(false),
    _WaitFailureUnsafe(false),
    _SwapChain(nullptr),
    _SwapChainNotifier(nullptr),
    _RenderTargetViewDescriptorHeap(nullptr),
    _FrameFence(nullptr),
    _FrameFenceEvent(nullptr),
    _FrameFenceValue(0),
    _ImageFenceValue(0),
    _ImageFence(nullptr),
    _ImageCommandQueue(nullptr),
    _ImageCommandAllocator(nullptr),
    _ImageCommandList(nullptr),
    _PendingImageUploadBuffer(nullptr),
    _PendingImageFenceValue(0),
    _PendingImageFenceValid(false),
    _ScreenshotEvent(nullptr),
    _ScreenshotFenceValue(0),
    _ScreenshotFence(nullptr),
    _ScreenshotCommandAllocator(nullptr),
    _ScreenshotCommandList(nullptr),
    _PendingScreenshot{},
    _ScreenshotQueueFailed(false),
    _ScreenshotDeviceLost(false),
    _ImGuiFontAtlas(nullptr),
    _ImGuiContextOwned(false),
    _IDXGISwapChainPresent(nullptr),
    _IDXGISwapChainResizeBuffers(nullptr),
    _IDXGISwapChainResizeTarget(nullptr),
    _IDXGISwapChain3ResizeBuffers1(nullptr),
    _ID3D12CommandQueueExecuteCommandLists(nullptr),
    _IDXGISwapChain1Present1(nullptr)
{
}

DX12Hook_t::~DX12Hook_t()
{
    INGAMEOVERLAY_INFO("DX12 Hook removed");

    _ResetRenderState(OverlayHookState::Removing);

    if (_WindowsHooked)
        delete WindowHook_t::Inst();

    _Instance->UnhookAll();
    _Instance = nullptr;
}

DX12Hook_t* DX12Hook_t::Inst()
{
    if (_Instance == nullptr)
        _Instance = new DX12Hook_t();

    return _Instance;
}

const char* DX12Hook_t::GetLibraryName() const
{
    return LibraryName.c_str();
}

RendererHookType_t DX12Hook_t::GetRendererHookType() const
{
    return RendererHookType_t::DirectX12;
}

void DX12Hook_t::LoadFunctions(
    decltype(_IDXGISwapChainPresent) presentFcn,
    decltype(_IDXGISwapChainResizeBuffers) resizeBuffersFcn,
    decltype(_IDXGISwapChainResizeTarget) resizeTargetFcn,
    decltype(_IDXGISwapChain1Present1) present1Fcn,
    decltype(_IDXGISwapChain3ResizeBuffers1) resizeBuffers1Fcn,
    decltype(_ID3D12CommandQueueExecuteCommandLists) executeCommandListsFcn)
{
    _IDXGISwapChainPresent = presentFcn;
    _IDXGISwapChainResizeBuffers = resizeBuffersFcn;
    _IDXGISwapChainResizeTarget = resizeTargetFcn;

    _IDXGISwapChain1Present1 = present1Fcn;

    _IDXGISwapChain3ResizeBuffers1 = resizeBuffers1Fcn;

    _ID3D12CommandQueueExecuteCommandLists = executeCommandListsFcn;
}

std::weak_ptr<RendererTexture_t> DX12Hook_t::AllocImageResource()
{
    auto shaderRessourceView = _GetFreeShaderRessourceView();
    
    if (shaderRessourceView.Id == ShaderRessourceView_t::InvalidId)
        return std::weak_ptr<RendererTexture_t>{};
    
    DX12Texture_t* pTextureData = new DX12Texture_t;
    pTextureData->ImGuiTextureId = shaderRessourceView.GpuHandle.ptr;
    pTextureData->CpuHandle = shaderRessourceView.CpuHandle;
    pTextureData->Id = shaderRessourceView.Id;
    
    auto image = std::shared_ptr<RendererTexture_t>((RendererTexture_t*)pTextureData, [this](RendererTexture_t* handle)
    {
        if (handle != nullptr)
        {
            auto pTextureData = static_cast<DX12Texture_t*>(handle);
            SafeRelease(pTextureData->pTexture);
            _ReleaseShaderRessourceView(pTextureData->Id);
    
            delete pTextureData;
        }
    });
    
    _ImageResources.emplace(image);
    
    return image;
}

void DX12Hook_t::LoadImageResource(RendererTextureLoadParameter_t& loadParameter)
{
    _ImageResourcesToLoad.emplace_back(loadParameter);
}

void DX12Hook_t::ReleaseImageResource(std::weak_ptr<RendererTexture_t> resource)
{
    auto ptr = resource.lock();
    if (ptr)
    {
        auto it = _ImageResources.find(ptr);
        if (it != _ImageResources.end())
        {
            _ImageResources.erase(it);
            _ImageResourcesToRelease.emplace_back(RendererTextureReleaseParameter_t
            {
                std::move(ptr),
                _CurrentFrame
            });
        }
    }
}

void DX12Hook_t::SetLibraryPath(std::filesystem::path const& libraryPath)
{
    LibraryPath = libraryPath;
    LibraryName = LibraryPath.string();
}

}// namespace InGameOverlay
