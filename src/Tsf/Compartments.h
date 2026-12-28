#pragma once

#include "Tsf/ComPtr.h"

#include <msctf.h>

namespace tekito::tsf {

inline ComPtr<ITfCompartment> CompartmentOn(IUnknown* object, REFGUID guid) {
    ComPtr<ITfCompartmentMgr> manager;
    ComPtr<ITfCompartment> compartment;
    if (object && SUCCEEDED(object->QueryInterface(IID_PPV_ARGS(manager.Put())))) {
        (void)manager->GetCompartment(guid, compartment.Put());
    }
    return compartment;
}

inline ComPtr<ITfCompartment> ThreadCompartment(ITfThreadMgr* threadManager, REFGUID guid) {
    return CompartmentOn(threadManager, guid);
}

inline bool ReadCompartment(ITfCompartment* compartment, LONG& value) {
    if (!compartment) return false;
    VARIANT variant;
    VariantInit(&variant);
    const bool read = SUCCEEDED(compartment->GetValue(&variant)) && variant.vt == VT_I4;
    if (read) value = variant.lVal;
    VariantClear(&variant);
    return read;
}

inline bool IsCompartmentSet(IUnknown* object, REFGUID guid) {
    LONG value = 0;
    return ReadCompartment(CompartmentOn(object, guid).Get(), value) && value != 0;
}

// Writes the value unless it is already there, so listeners hear only real
// changes.
inline void WriteCompartment(ITfCompartment* compartment, TfClientId clientId, LONG value) {
    LONG current = 0;
    if (!compartment || (ReadCompartment(compartment, current) && current == value)) return;
    VARIANT variant;
    VariantInit(&variant);
    variant.vt = VT_I4;
    variant.lVal = value;
    (void)compartment->SetValue(clientId, &variant);
}

}  // namespace tekito::tsf
