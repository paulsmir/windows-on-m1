/*
 * engine.c - H0 engine adapter for the Windows Biometric Service.
 *
 * Contract: winbio_adapter.h and Microsoft Learn, "Creating an Engine Adapter" and the reference page
 * of each function. Interface version 3: version 4 is for sensors that keep a secret away from Windows,
 * and this one keeps none, so it does not claim it.
 *
 * Matching compares a finger number with the number in the stored template. See h0core.h.
 */
#include <windows.h>
#include <bcrypt.h>
#include <winbio_types.h>
#include <winbio_err.h>
#ifndef ARGUMENT_PRESENT /* winbio_adapter.h needs it; the user-mode headers do not define it */
#define ARGUMENT_PRESENT(p) ((p) != NULL)
#endif
#include <winbio_adapter.h>

#include "h0core.h"
#include "h0log.h"
#include "h0names.h"

#define H0_SHA1_SIZE 20u
#define H0_SHA1_OID "1.3.14.3.2.26" /* the only hash the framework uses */

typedef struct _WINIBIO_ENGINE_CONTEXT {
    H0_ENROLLMENT Enrollment;
    WINBIO_BIOMETRIC_SUBTYPE EnrollSubFactor;
    ULONG Feature; /* finger number of the current sample, 0 when there is none */
    BOOLEAN HashSelected;
    UCHAR Hash[H0_SHA1_SIZE];
    PUCHAR Payload; /* copy handed to the framework, valid until ClearContext */
    SIZE_T PayloadSize;
} H0_ENGINE;

static const GUID H0Format = H0_FORMAT_GUID;
/* A list of OIDs ends with an empty string. */
static UCHAR H0HashOids[] = H0_SHA1_OID "\0";

static void H0Say(PCWSTR what, HRESULT hr)
{
    H0Log(H0_LOG_ENGINE, SUCCEEDED(hr) ? EVENTLOG_INFORMATION_TYPE : EVENTLOG_WARNING_TYPE, L"%s hr=0x%08lX", what,
          (ULONG)hr);
}

/* The context, or NULL with *hr set. */
static H0_ENGINE *H0Context(PWINBIO_PIPELINE pipeline, HRESULT *hr)
{
    if (pipeline == NULL) {
        *hr = E_POINTER;
        return NULL;
    }
    *hr = pipeline->EngineContext != NULL ? S_OK : WINBIO_E_INVALID_DEVICE_STATE;
    return pipeline->EngineContext;
}

static void H0DropPayload(H0_ENGINE *e)
{
    if (e->Payload != NULL) {
        SecureZeroMemory(e->Payload, e->PayloadSize);
        HeapFree(GetProcessHeap(), 0, e->Payload);
    }
    e->Payload = NULL;
    e->PayloadSize = 0;
}

static void H0Clear(H0_ENGINE *e)
{
    /* The selected hash algorithm survives, as its reference page demands. */
    h0_enroll_end(&e->Enrollment);
    e->EnrollSubFactor = WINBIO_SUBTYPE_NO_INFORMATION;
    e->Feature = 0;
    ZeroMemory(e->Hash, sizeof(e->Hash));
    H0DropPayload(e);
}

static HRESULT H0HashTemplate(H0_ENGINE *e, const UCHAR *data, SIZE_T size, PUCHAR *hash, SIZE_T *hashSize)
{
    NTSTATUS status;

    *hash = NULL;
    *hashSize = 0;
    if (!e->HashSelected) {
        return S_OK;
    }
    status = BCryptHash(BCRYPT_SHA1_ALG_HANDLE, NULL, 0, (PUCHAR)data, (ULONG)size, e->Hash, sizeof(e->Hash));
    if (!BCRYPT_SUCCESS(status)) {
        return HRESULT_FROM_NT(status);
    }
    *hash = e->Hash;
    *hashSize = sizeof(e->Hash);
    return S_OK;
}

static HRESULT WINAPI H0Attach(PWINBIO_PIPELINE pipeline)
{
    if (pipeline == NULL) {
        return E_POINTER;
    }
    if (pipeline->EngineContext != NULL) {
        return WINBIO_E_INVALID_DEVICE_STATE;
    }
    pipeline->EngineContext = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(H0_ENGINE));
    H0Say(L"attach", pipeline->EngineContext != NULL ? S_OK : E_OUTOFMEMORY);
    return pipeline->EngineContext != NULL ? S_OK : E_OUTOFMEMORY;
}

static HRESULT WINAPI H0Detach(PWINBIO_PIPELINE pipeline)
{
    if (pipeline == NULL) {
        return E_POINTER;
    }
    if (pipeline->EngineContext != NULL) {
        H0Clear(pipeline->EngineContext);
        HeapFree(GetProcessHeap(), 0, pipeline->EngineContext);
        pipeline->EngineContext = NULL;
    }
    return S_OK;
}

static HRESULT WINAPI H0ClearContext(PWINBIO_PIPELINE pipeline)
{
    if (pipeline == NULL) {
        return E_POINTER;
    }
    if (pipeline->EngineContext != NULL) {
        H0Clear(pipeline->EngineContext);
    }
    return S_OK;
}

static HRESULT WINAPI H0QueryPreferredFormat(PWINBIO_PIPELINE pipeline, PWINBIO_REGISTERED_FORMAT standard,
                                             PWINBIO_UUID vendor)
{
    if (pipeline == NULL || standard == NULL || vendor == NULL) {
        return E_POINTER;
    }
    standard->Owner = WINBIO_NO_FORMAT_OWNER_AVAILABLE;
    standard->Type = WINBIO_NO_FORMAT_TYPE_AVAILABLE;
    *vendor = H0Format;
    return S_OK;
}

static HRESULT WINAPI H0QueryIndexVectorSize(PWINBIO_PIPELINE pipeline, PSIZE_T count)
{
    if (pipeline == NULL || count == NULL) {
        return E_POINTER;
    }
    *count = 0; /* no index: every template is compared */
    return S_OK;
}

static HRESULT WINAPI H0QueryHashAlgorithms(PWINBIO_PIPELINE pipeline, PSIZE_T count, PSIZE_T size, PUCHAR *buffer)
{
    if (pipeline == NULL || count == NULL || size == NULL || buffer == NULL) {
        return E_POINTER;
    }
    *count = 1;
    *size = sizeof(H0_SHA1_OID) + 1; /* its own terminator, then the empty string */
    *buffer = H0HashOids;
    return S_OK;
}

static HRESULT WINAPI H0SetHashAlgorithm(PWINBIO_PIPELINE pipeline, SIZE_T size, PUCHAR buffer)
{
    HRESULT hr;
    H0_ENGINE *e = H0Context(pipeline, &hr);

    if (e == NULL) {
        return hr;
    }
    if (buffer == NULL) {
        return E_POINTER;
    }
    if (size < sizeof(H0_SHA1_OID) || memcmp(buffer, H0_SHA1_OID, sizeof(H0_SHA1_OID)) != 0) {
        return E_INVALIDARG;
    }
    e->HashSelected = TRUE;
    return S_OK;
}

static HRESULT WINAPI H0QuerySampleHint(PWINBIO_PIPELINE pipeline, PSIZE_T hint)
{
    if (pipeline == NULL || hint == NULL) {
        return E_POINTER;
    }
    *hint = H0_SAMPLES_NEEDED;
    return S_OK;
}

static HRESULT WINAPI H0AcceptSampleData(PWINBIO_PIPELINE pipeline, PWINBIO_BIR sample, SIZE_T size,
                                         WINBIO_BIR_PURPOSE purpose, PWINBIO_REJECT_DETAIL reject)
{
    HRESULT hr;
    WINBIO_BIR bir;
    uint32_t finger = 0;
    H0_ENGINE *e = H0Context(pipeline, &hr);

    UNREFERENCED_PARAMETER(purpose);
    if (e == NULL) {
        return hr;
    }
    if (sample == NULL || reject == NULL) {
        return E_POINTER;
    }
    *reject = 0;
    e->Feature = 0;
    if (size < sizeof(bir)) {
        return E_INVALIDARG;
    }
    CopyMemory(&bir, sample, sizeof(bir));
    if (!h0_range_ok(bir.VendorDataBlock.Offset, bir.VendorDataBlock.Size, size) ||
        !h0_sample_parse((const UCHAR *)sample + bir.VendorDataBlock.Offset, bir.VendorDataBlock.Size, &finger)) {
        *reject = WINBIO_FP_POOR_QUALITY;
        H0Say(L"sample refused", WINBIO_E_BAD_CAPTURE);
        return WINBIO_E_BAD_CAPTURE;
    }
    e->Feature = finger;
    return S_OK;
}

static HRESULT WINAPI H0ExportEngineData(PWINBIO_PIPELINE pipeline, WINBIO_BIR_DATA_FLAGS flags, PWINBIO_BIR *sample,
                                         PSIZE_T size)
{
    UNREFERENCED_PARAMETER(pipeline);
    UNREFERENCED_PARAMETER(flags);
    if (sample != NULL) {
        *sample = NULL;
    }
    if (size != NULL) {
        *size = 0;
    }
    return E_NOTIMPL;
}

/*
 * Walks the records selected by the last query and stops at the first one of this finger.
 * S_OK and *record, or WINBIO_E_NO_MATCH. The record's pointers belong to the storage adapter.
 */
static HRESULT H0FindFinger(PWINBIO_PIPELINE pipeline, ULONG finger, PWINBIO_STORAGE_RECORD record)
{
    SIZE_T count = 0, i;
    HRESULT hr = WbioStorageGetRecordCount(pipeline, &count);

    if (FAILED(hr)) {
        return hr;
    }
    if (count == 0) {
        return WINBIO_E_NO_MATCH;
    }
    hr = WbioStorageFirstRecord(pipeline);
    for (i = 0; SUCCEEDED(hr) && i < count; i++) {
        ZeroMemory(record, sizeof(*record));
        hr = WbioStorageGetCurrentRecord(pipeline, record);
        if (FAILED(hr)) {
            return hr;
        }
        if (h0_template_match(record->TemplateBlob, record->TemplateBlobSize, finger)) {
            return S_OK;
        }
        if (i + 1 < count) {
            hr = WbioStorageNextRecord(pipeline);
        }
    }
    return FAILED(hr) && hr != WINBIO_E_DATABASE_NO_MORE_RECORDS ? hr : WINBIO_E_NO_MATCH;
}

static HRESULT H0FindAnywhere(PWINBIO_PIPELINE pipeline, ULONG finger, PWINBIO_STORAGE_RECORD record)
{
    ULONG none[1] = { 0 };
    HRESULT hr = WbioStorageQueryByContent(pipeline, WINBIO_SUBTYPE_ANY, none, 0);

    if (hr == WINBIO_E_DATABASE_NO_RESULTS) {
        return WINBIO_E_NO_MATCH;
    }
    return FAILED(hr) ? hr : H0FindFinger(pipeline, finger, record);
}

/* Hands payload and hash of a matched record to the framework. */
static HRESULT H0GiveRecord(H0_ENGINE *e, const WINBIO_STORAGE_RECORD *record, PUCHAR *payload, PSIZE_T payloadSize,
                            PUCHAR *hash, PSIZE_T hashSize)
{
    HRESULT hr = H0HashTemplate(e, record->TemplateBlob, record->TemplateBlobSize, hash, hashSize);

    if (FAILED(hr)) {
        return hr;
    }
    H0DropPayload(e);
    if (record->PayloadBlob != NULL && record->PayloadBlobSize != 0) {
        e->Payload = HeapAlloc(GetProcessHeap(), 0, record->PayloadBlobSize);
        if (e->Payload == NULL) {
            *hash = NULL;
            *hashSize = 0;
            return E_OUTOFMEMORY;
        }
        CopyMemory(e->Payload, record->PayloadBlob, record->PayloadBlobSize);
        e->PayloadSize = record->PayloadBlobSize;
    }
    *payload = e->Payload;
    *payloadSize = e->PayloadSize;
    return S_OK;
}

static HRESULT WINAPI H0VerifyFeatureSet(PWINBIO_PIPELINE pipeline, PWINBIO_IDENTITY identity,
                                         WINBIO_BIOMETRIC_SUBTYPE subFactor, PBOOLEAN match, PUCHAR *payload,
                                         PSIZE_T payloadSize, PUCHAR *hash, PSIZE_T hashSize,
                                         PWINBIO_REJECT_DETAIL reject)
{
    WINBIO_STORAGE_RECORD record;
    HRESULT hr;
    H0_ENGINE *e = H0Context(pipeline, &hr);

    if (e == NULL) {
        return hr;
    }
    if (identity == NULL || match == NULL || payload == NULL || payloadSize == NULL || hash == NULL ||
        hashSize == NULL || reject == NULL) {
        return E_POINTER;
    }
    *match = FALSE;
    *payload = NULL;
    *payloadSize = 0;
    *hash = NULL;
    *hashSize = 0;
    *reject = 0;
    if (e->Feature == 0) {
        return WINBIO_E_INVALID_DEVICE_STATE;
    }
    hr = WbioStorageQueryBySubject(pipeline, identity, subFactor);
    if (hr == WINBIO_E_DATABASE_NO_RESULTS) {
        hr = WINBIO_E_NO_MATCH;
    }
    if (SUCCEEDED(hr)) {
        hr = H0FindFinger(pipeline, e->Feature, &record);
    }
    if (SUCCEEDED(hr)) {
        hr = H0GiveRecord(e, &record, payload, payloadSize, hash, hashSize);
        *match = SUCCEEDED(hr);
    }
    H0Say(L"verify", hr);
    return hr;
}

static HRESULT WINAPI H0IdentifyFeatureSet(PWINBIO_PIPELINE pipeline, PWINBIO_IDENTITY identity,
                                           PWINBIO_BIOMETRIC_SUBTYPE subFactor, PUCHAR *payload, PSIZE_T payloadSize,
                                           PUCHAR *hash, PSIZE_T hashSize, PWINBIO_REJECT_DETAIL reject)
{
    WINBIO_STORAGE_RECORD record;
    HRESULT hr;
    H0_ENGINE *e = H0Context(pipeline, &hr);

    if (e == NULL) {
        return hr;
    }
    if (identity == NULL || subFactor == NULL || payload == NULL || payloadSize == NULL || hash == NULL ||
        hashSize == NULL || reject == NULL) {
        return E_POINTER;
    }
    ZeroMemory(identity, sizeof(*identity));
    identity->Type = WINBIO_ID_TYPE_NULL;
    *subFactor = WINBIO_SUBTYPE_NO_INFORMATION;
    *payload = NULL;
    *payloadSize = 0;
    *hash = NULL;
    *hashSize = 0;
    *reject = 0;
    if (e->Feature == 0) {
        return WINBIO_E_INVALID_DEVICE_STATE;
    }
    hr = H0FindAnywhere(pipeline, e->Feature, &record);
    if (SUCCEEDED(hr)) {
        hr = H0GiveRecord(e, &record, payload, payloadSize, hash, hashSize);
    }
    if (SUCCEEDED(hr)) {
        *identity = *record.Identity;
        *subFactor = record.SubFactor;
    }
    H0Say(e->Feature == 1 ? L"identify finger=1" : L"identify finger=2", hr);
    return hr;
}

static HRESULT WINAPI H0CreateEnrollment(PWINBIO_PIPELINE pipeline)
{
    HRESULT hr;
    H0_ENGINE *e = H0Context(pipeline, &hr);

    if (e == NULL) {
        return hr;
    }
    hr = h0_enroll_begin(&e->Enrollment) ? S_OK : WINBIO_E_INVALID_DEVICE_STATE;
    H0Say(L"enrolment begin", hr);
    return hr;
}

static HRESULT H0EnrollResult(H0_ENROLL state, PWINBIO_REJECT_DETAIL reject)
{
    switch (state) {
    case H0_ENROLL_DONE:
        return S_OK;
    case H0_ENROLL_MORE:
        return WINBIO_I_MORE_DATA;
    case H0_ENROLL_REJECT:
        *reject = WINBIO_FP_MERGE_FAILURE;
        return WINBIO_E_BAD_CAPTURE;
    default:
        return WINBIO_E_INVALID_DEVICE_STATE;
    }
}

static HRESULT WINAPI H0UpdateEnrollment(PWINBIO_PIPELINE pipeline, PWINBIO_REJECT_DETAIL reject)
{
    HRESULT hr;
    H0_ENGINE *e = H0Context(pipeline, &hr);

    if (e == NULL) {
        return hr;
    }
    if (reject == NULL) {
        return E_POINTER;
    }
    *reject = 0;
    if (e->Feature == 0) {
        return WINBIO_E_INVALID_DEVICE_STATE;
    }
    hr = H0EnrollResult(h0_enroll_add(&e->Enrollment, e->Feature), reject);
    H0Say(L"enrolment sample", hr);
    return hr;
}

static HRESULT WINAPI H0GetEnrollmentStatus(PWINBIO_PIPELINE pipeline, PWINBIO_REJECT_DETAIL reject)
{
    HRESULT hr;
    H0_ENGINE *e = H0Context(pipeline, &hr);

    if (e == NULL) {
        return hr;
    }
    if (reject == NULL) {
        return E_POINTER;
    }
    *reject = 0;
    return H0EnrollResult(h0_enroll_state(&e->Enrollment), reject);
}

static HRESULT WINAPI H0GetEnrollmentHash(PWINBIO_PIPELINE pipeline, PUCHAR *hash, PSIZE_T hashSize)
{
    H0_TEMPLATE t;
    HRESULT hr;
    H0_ENGINE *e = H0Context(pipeline, &hr);

    if (e == NULL) {
        return hr;
    }
    if (hash == NULL || hashSize == NULL) {
        return E_POINTER;
    }
    *hash = NULL;
    *hashSize = 0;
    if (!h0_enroll_template(&e->Enrollment, &t)) {
        return WINBIO_E_INVALID_DEVICE_STATE;
    }
    return H0HashTemplate(e, (const UCHAR *)&t, sizeof(t), hash, hashSize);
}

static HRESULT WINAPI H0CheckForDuplicate(PWINBIO_PIPELINE pipeline, PWINBIO_IDENTITY identity,
                                          PWINBIO_BIOMETRIC_SUBTYPE subFactor, PBOOLEAN duplicate)
{
    WINBIO_STORAGE_RECORD record;
    H0_TEMPLATE t;
    HRESULT hr;
    H0_ENGINE *e = H0Context(pipeline, &hr);

    if (e == NULL) {
        return hr;
    }
    if (identity == NULL || subFactor == NULL || duplicate == NULL) {
        return E_POINTER;
    }
    ZeroMemory(identity, sizeof(*identity));
    identity->Type = WINBIO_ID_TYPE_NULL;
    *subFactor = WINBIO_SUBTYPE_NO_INFORMATION;
    *duplicate = FALSE;
    if (!h0_enroll_template(&e->Enrollment, &t)) {
        return WINBIO_E_INVALID_DEVICE_STATE;
    }
    hr = H0FindAnywhere(pipeline, t.Finger, &record);
    if (hr == WINBIO_E_NO_MATCH) {
        return S_OK;
    }
    if (SUCCEEDED(hr)) {
        *identity = *record.Identity;
        *subFactor = record.SubFactor;
        *duplicate = TRUE;
    }
    return hr;
}

static HRESULT WINAPI H0CommitEnrollment(PWINBIO_PIPELINE pipeline, PWINBIO_IDENTITY identity,
                                         WINBIO_BIOMETRIC_SUBTYPE subFactor, PUCHAR payload, SIZE_T payloadSize)
{
    WINBIO_STORAGE_RECORD record;
    H0_TEMPLATE t;
    HRESULT hr;
    H0_ENGINE *e = H0Context(pipeline, &hr);

    if (e == NULL) {
        return hr;
    }
    if (identity == NULL || (payload == NULL && payloadSize != 0)) {
        return E_POINTER;
    }
    if (!h0_enroll_template(&e->Enrollment, &t)) {
        return WINBIO_E_INVALID_DEVICE_STATE;
    }
    ZeroMemory(&record, sizeof(record));
    record.Identity = identity;
    record.SubFactor = subFactor;
    record.TemplateBlob = (PUCHAR)&t;
    record.TemplateBlobSize = sizeof(t);
    record.PayloadBlob = payload;
    record.PayloadBlobSize = payloadSize;
    hr = WbioStorageAddRecord(pipeline, &record);
    H0Say(L"enrolment commit", hr);
    if (SUCCEEDED(hr)) {
        H0Clear(e); /* on failure the enrolment stays, so that commit can be repeated */
    }
    return hr;
}

static HRESULT WINAPI H0DiscardEnrollment(PWINBIO_PIPELINE pipeline)
{
    HRESULT hr;
    H0_ENGINE *e = H0Context(pipeline, &hr);

    if (e != NULL) {
        H0Clear(e);
        H0Say(L"enrolment discarded", S_OK);
    }
    return hr;
}

static HRESULT WINAPI H0ControlUnit(PWINBIO_PIPELINE pipeline, ULONG code, PUCHAR send, SIZE_T sendSize,
                                    PUCHAR receive, SIZE_T receiveSize, PSIZE_T receivedSize, PULONG status)
{
    UNREFERENCED_PARAMETER(pipeline);
    UNREFERENCED_PARAMETER(code);
    UNREFERENCED_PARAMETER(send);
    UNREFERENCED_PARAMETER(sendSize);
    UNREFERENCED_PARAMETER(receive);
    UNREFERENCED_PARAMETER(receiveSize);
    if (receivedSize != NULL) {
        *receivedSize = 0;
    }
    if (status != NULL) {
        *status = 0;
    }
    return WINBIO_E_INVALID_CONTROL_CODE;
}

static HRESULT WINAPI H0NotifyPowerChange(PWINBIO_PIPELINE pipeline, ULONG type)
{
    UNREFERENCED_PARAMETER(type);
    return pipeline != NULL ? S_OK : E_POINTER;
}

static HRESULT WINAPI H0Reserved(PWINBIO_PIPELINE pipeline, PWINBIO_IDENTITY identity)
{
    UNREFERENCED_PARAMETER(pipeline);
    UNREFERENCED_PARAMETER(identity);
    return E_NOTIMPL;
}

/* PipelineInit, PipelineCleanup, Activate, Deactivate and RefreshCache: nothing to do, no cache. */
static HRESULT WINAPI H0Nothing(PWINBIO_PIPELINE pipeline)
{
    return pipeline != NULL ? S_OK : E_POINTER;
}

static HRESULT WINAPI H0QueryExtendedInfo(PWINBIO_PIPELINE pipeline, PWINBIO_EXTENDED_ENGINE_INFO info, SIZE_T size)
{
    if (pipeline == NULL || info == NULL) {
        return E_POINTER;
    }
    if (size < sizeof(*info)) {
        return E_INVALIDARG;
    }
    ZeroMemory(info, sizeof(*info));
    info->GenericEngineCapabilities = 0; /* in particular, not a secure sensor */
    info->Factor = WINBIO_TYPE_FINGERPRINT;
    info->Specific.Fingerprint.EnrollmentRequirements.GeneralSamples = H0_SAMPLES_NEEDED;
    return S_OK;
}

static HRESULT WINAPI H0IdentifyAll(PWINBIO_PIPELINE pipeline, PSIZE_T count, PWINBIO_PRESENCE *presence)
{
    UNREFERENCED_PARAMETER(pipeline);
    if (count != NULL) {
        *count = 0;
    }
    if (presence != NULL) {
        *presence = NULL;
    }
    return E_NOTIMPL; /* for cameras that see several people */
}

static HRESULT WINAPI H0SetEnrollmentSelector(PWINBIO_PIPELINE pipeline, ULONGLONG selector)
{
    UNREFERENCED_PARAMETER(selector);
    return pipeline != NULL ? S_OK : E_POINTER;
}

static HRESULT WINAPI H0SetEnrollmentParameters(PWINBIO_PIPELINE pipeline,
                                                PWINBIO_EXTENDED_ENROLLMENT_PARAMETERS parameters)
{
    HRESULT hr;
    H0_ENGINE *e = H0Context(pipeline, &hr);

    if (e == NULL) {
        return hr;
    }
    if (parameters == NULL) {
        return E_POINTER;
    }
    if (parameters->Size < sizeof(*parameters)) {
        return E_INVALIDARG;
    }
    e->EnrollSubFactor = parameters->SubFactor;
    return S_OK;
}

static HRESULT WINAPI H0QueryEnrollmentStatus(PWINBIO_PIPELINE pipeline, PWINBIO_EXTENDED_ENROLLMENT_STATUS status,
                                              SIZE_T size)
{
    HRESULT hr;
    ULONG percent;
    H0_ENGINE *e = H0Context(pipeline, &hr);

    if (e == NULL) {
        return hr;
    }
    if (status == NULL) {
        return E_POINTER;
    }
    if (size < sizeof(*status)) {
        return E_INVALIDARG;
    }
    ZeroMemory(status, sizeof(*status));
    status->Factor = WINBIO_TYPE_FINGERPRINT;
    if (h0_enroll_state(&e->Enrollment) == H0_ENROLL_NONE) {
        status->TemplateStatus = WINBIO_E_INVALID_OPERATION; /* as the reference page asks */
        return S_OK;
    }
    percent = h0_enroll_percent(&e->Enrollment);
    status->TemplateStatus = H0EnrollResult(h0_enroll_state(&e->Enrollment), &status->RejectDetail);
    status->PercentComplete = percent;
    status->SubFactor = e->EnrollSubFactor;
    status->Specific.Fingerprint.GeneralSamples = percent;
    return S_OK;
}

static HRESULT WINAPI H0SelectCalibrationFormat(PWINBIO_PIPELINE pipeline, PWINBIO_UUID formats, SIZE_T count,
                                                PWINBIO_UUID selected, PSIZE_T maxSize)
{
    UNREFERENCED_PARAMETER(pipeline);
    UNREFERENCED_PARAMETER(formats);
    UNREFERENCED_PARAMETER(count);
    UNREFERENCED_PARAMETER(selected);
    UNREFERENCED_PARAMETER(maxSize);
    return E_NOTIMPL;
}

static HRESULT WINAPI H0QueryCalibrationData(PWINBIO_PIPELINE pipeline, PBOOLEAN repeat, PUCHAR buffer, PSIZE_T size,
                                             SIZE_T maxSize)
{
    UNREFERENCED_PARAMETER(pipeline);
    UNREFERENCED_PARAMETER(repeat);
    UNREFERENCED_PARAMETER(buffer);
    UNREFERENCED_PARAMETER(size);
    UNREFERENCED_PARAMETER(maxSize);
    return E_NOTIMPL;
}

static HRESULT WINAPI H0SetAccountPolicy(PWINBIO_PIPELINE pipeline, PWINBIO_ACCOUNT_POLICY policy, SIZE_T count)
{
    UNREFERENCED_PARAMETER(policy);
    UNREFERENCED_PARAMETER(count);
    return pipeline != NULL ? S_OK : E_POINTER; /* anti-spoofing policy; nothing here could honour it */
}

static WINBIO_ENGINE_INTERFACE H0Interface = {
    .Version = WINBIO_ENGINE_INTERFACE_VERSION_3,
    .Type = WINBIO_ADAPTER_TYPE_ENGINE,
    .Size = FIELD_OFFSET(WINBIO_ENGINE_INTERFACE, CreateKey), /* the end of the version 3 table */
    .AdapterId = H0_ENGINE_GUID,
    .Attach = H0Attach,
    .Detach = H0Detach,
    .ClearContext = H0ClearContext,
    .QueryPreferredFormat = H0QueryPreferredFormat,
    .QueryIndexVectorSize = H0QueryIndexVectorSize,
    .QueryHashAlgorithms = H0QueryHashAlgorithms,
    .SetHashAlgorithm = H0SetHashAlgorithm,
    .QuerySampleHint = H0QuerySampleHint,
    .AcceptSampleData = H0AcceptSampleData,
    .ExportEngineData = H0ExportEngineData,
    .VerifyFeatureSet = H0VerifyFeatureSet,
    .IdentifyFeatureSet = H0IdentifyFeatureSet,
    .CreateEnrollment = H0CreateEnrollment,
    .UpdateEnrollment = H0UpdateEnrollment,
    .GetEnrollmentStatus = H0GetEnrollmentStatus,
    .GetEnrollmentHash = H0GetEnrollmentHash,
    .CheckForDuplicate = H0CheckForDuplicate,
    .CommitEnrollment = H0CommitEnrollment,
    .DiscardEnrollment = H0DiscardEnrollment,
    .ControlUnit = H0ControlUnit,
    .ControlUnitPrivileged = H0ControlUnit,
    .NotifyPowerChange = H0NotifyPowerChange,
    .Reserved_1 = H0Reserved,
    .PipelineInit = H0Nothing,
    .PipelineCleanup = H0Nothing,
    .Activate = H0Nothing,
    .Deactivate = H0Nothing,
    .QueryExtendedInfo = H0QueryExtendedInfo,
    .IdentifyAll = H0IdentifyAll,
    .SetEnrollmentSelector = H0SetEnrollmentSelector,
    .SetEnrollmentParameters = H0SetEnrollmentParameters,
    .QueryExtendedEnrollmentStatus = H0QueryEnrollmentStatus,
    .RefreshCache = H0Nothing,
    .SelectCalibrationFormat = H0SelectCalibrationFormat,
    .QueryCalibrationData = H0QueryCalibrationData,
    .SetAccountPolicy = H0SetAccountPolicy,
};

HRESULT WINAPI WbioQueryEngineInterface(PWINBIO_ENGINE_INTERFACE *engineInterface)
{
    if (engineInterface == NULL) {
        return E_POINTER;
    }
    *engineInterface = &H0Interface;
    H0Say(L"loaded by the biometric service", S_OK);
    return S_OK;
}

BOOL WINAPI DllMain(HINSTANCE instance, DWORD reason, LPVOID reserved)
{
    UNREFERENCED_PARAMETER(reserved);
    if (reason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(instance);
    }
    return TRUE;
}
