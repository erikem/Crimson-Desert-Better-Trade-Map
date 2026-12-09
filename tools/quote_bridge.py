"""Read native map quotes from the ASI for the current game process."""

import ctypes as ct
from ctypes import wintypes as wt
import struct
import time

import probe_runtime as runtime


MAGIC = 0x42544D31
VERSION = 1
CAPACITY = 876
IDLE, SUBMITTED, PROCESSING, COMPLETE, REJECTED, STARTUP_ERROR = range(6)
HEADER = struct.Struct("<IIiIQQ")
ROW = struct.Struct("<HHHHBBHHHq")
SIZE = HEADER.size + CAPACITY * ROW.size


class QuoteBridge:
    def __init__(self, pid):
        name = f"Local\\BetterTradeMapQuote-{pid}"
        win = runtime.win32_function
        create_mutex = win("kernel32", "CreateMutexW", wt.HANDLE, wt.LPVOID, wt.BOOL, wt.LPCWSTR)
        open_mapping = win("kernel32", "OpenFileMappingW", wt.HANDLE, wt.DWORD, wt.BOOL, wt.LPCWSTR)
        map_view = win("kernel32", "MapViewOfFile", wt.LPVOID, wt.HANDLE, wt.DWORD, wt.DWORD, wt.DWORD, ct.c_size_t)
        self.close_handle = win("kernel32", "CloseHandle", wt.BOOL, wt.HANDLE)
        self.unmap = win("kernel32", "UnmapViewOfFile", wt.BOOL, wt.LPCVOID)
        self.flush = win("kernel32", "FlushProcessWriteBuffers", None)
        self.address = None
        self.mutex = create_mutex(None, False, name + "-Client")
        error = ct.get_last_error()
        if not self.mutex:
            raise ct.WinError(error)
        if error == 183:
            self.close()
            raise RuntimeError("TRADE_NATIVE_BRIDGE_CLIENT_ALREADY_RUNNING")
        try:
            mapping = open_mapping(0x0006, False, name)
            if not mapping:
                error = ct.get_last_error()
                if error == 2:
                    raise RuntimeError("TRADE_NATIVE_ASI_NOT_LOADED")
                raise ct.WinError(error)
            try:
                self.address = map_view(mapping, 0x0006, 0, 0, SIZE)
                if not self.address:
                    raise ct.WinError(ct.get_last_error())
            finally:
                self.close_handle(mapping)
            self.data = (ct.c_ubyte * SIZE).from_address(self.address)
        except BaseException:
            self.close()
            raise

    def close(self):
        if self.address:
            self.unmap(self.address)
        self.close_handle(self.mutex)

    def state(self):
        magic, version, state, _, _, _ = HEADER.unpack_from(self.data)
        if not magic:
            return None
        if (magic, version) != (MAGIC, VERSION):
            raise RuntimeError(f"TRADE_NATIVE_BRIDGE_PROTOCOL_MISMATCH magic={magic:#x} version={version}")
        if state == STARTUP_ERROR:
            raise RuntimeError("TRADE_NATIVE_ASI_STARTUP_ERROR")
        if state not in (IDLE, SUBMITTED, PROCESSING, COMPLETE, REJECTED):
            raise RuntimeError(f"TRADE_NATIVE_BRIDGE_STATE_INVALID state={state}")
        return state

    def quotes(self, requests, player, knowledge_levels, active):
        if not requests:
            return ()
        if len(requests) > CAPACITY:
            raise RuntimeError(f"TRADE_NATIVE_BRIDGE_CAPACITY count={len(requests)}")
        deadline = time.monotonic() + 2.5
        while self.state() in (None, SUBMITTED, PROCESSING):
            if not active():
                return None
            if time.monotonic() >= deadline:
                raise RuntimeError("TRADE_NATIVE_MAP_THREAD_TIMEOUT")
            time.sleep(0.01)
        for index, request in enumerate(requests):
            ROW.pack_into(self.data, HEADER.size + index * ROW.size, *request, 0, 0, 0, 0, 0)
        struct.pack_into("<IQQ", self.data, 12, len(requests), player, knowledge_levels)
        self.flush()
        struct.pack_into("<i", self.data, 8, SUBMITTED)
        while active():
            state = self.state()
            if state == COMPLETE:
                results = []
                for index, request in enumerate(requests):
                    response = ROW.unpack_from(self.data, HEADER.size + index * ROW.size)
                    if tuple(request) != response[:5] or response[5] not in (0, 1):
                        raise RuntimeError(f"TRADE_NATIVE_BRIDGE_RESPONSE_INVALID index={index}")
                    results.append((response[6], response[7], response[9]) if response[5] else None)
                return results
            if state == REJECTED:
                return None
            if time.monotonic() >= deadline:
                raise RuntimeError("TRADE_NATIVE_MAP_THREAD_TIMEOUT")
            time.sleep(0.01)
        return None
