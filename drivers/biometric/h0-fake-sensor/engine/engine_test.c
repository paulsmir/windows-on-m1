/*
 * engine_test.c - drives the engine adapter the way the biometric service does, with a storage adapter
 * in memory. An ordinary program: it installs nothing and needs no privilege. build.ps1 runs it.
 */
#include <windows.h>
#include <stdio.h>
#include <winbio_types.h>
#include <winbio_err.h>
#ifndef ARGUMENT_PRESENT
#define ARGUMENT_PRESENT(p) ((p) != NULL)
#endif
#include <winbio_adapter.h>

#include "h0bir.h"

static int failures;
#define CHECK(x) do { if (!(x)) { printf("FAIL line %d: %s\n", __LINE__, #x); failures++; } } while (0)

typedef struct ROW {
    WINBIO_IDENTITY Identity;
    WINBIO_BIOMETRIC_SUBTYPE SubFactor;
    UCHAR Template[64], Payload[64];
    SIZE_T TemplateSize, PayloadSize;
} ROW;
static ROW rows[4];
static SIZE_T rowCount, result[4], resultCount, cursor;
static HRESULT addResult = S_OK;

static HRESULT WINAPI Add(PWINBIO_PIPELINE p, PWINBIO_STORAGE_RECORD r)
{
    ROW *row = &rows[rowCount];
    UNREFERENCED_PARAMETER(p);
    if (FAILED(addResult)) return addResult;
    row->Identity = *r->Identity;
    row->SubFactor = r->SubFactor;
    CopyMemory(row->Template, r->TemplateBlob, r->TemplateBlobSize);
    row->TemplateSize = r->TemplateBlobSize;
    if (r->PayloadBlobSize) CopyMemory(row->Payload, r->PayloadBlob, r->PayloadBlobSize);
    row->PayloadSize = r->PayloadBlobSize;
    rowCount++;
    return S_OK;
}
static HRESULT Select(const WINBIO_IDENTITY *who)
{
    SIZE_T i;
    resultCount = cursor = 0;
    for (i = 0; i < rowCount; i++) {
        if (who == NULL || memcmp(who, &rows[i].Identity, sizeof(*who)) == 0) result[resultCount++] = i;
    }
    return resultCount ? S_OK : WINBIO_E_DATABASE_NO_RESULTS;
}
static HRESULT WINAPI BySubject(PWINBIO_PIPELINE p, PWINBIO_IDENTITY who, WINBIO_BIOMETRIC_SUBTYPE sub)
{ UNREFERENCED_PARAMETER(p); UNREFERENCED_PARAMETER(sub); return Select(who); }
static HRESULT WINAPI ByContent(PWINBIO_PIPELINE p, WINBIO_BIOMETRIC_SUBTYPE sub, ULONG v[], SIZE_T n)
{ UNREFERENCED_PARAMETER(p); UNREFERENCED_PARAMETER(sub); CHECK(v != NULL && n == 0); return Select(NULL); }
static HRESULT WINAPI Count(PWINBIO_PIPELINE p, PSIZE_T n)
{ UNREFERENCED_PARAMETER(p); *n = resultCount; return S_OK; }
static HRESULT WINAPI First(PWINBIO_PIPELINE p)
{ UNREFERENCED_PARAMETER(p); cursor = 0; return resultCount ? S_OK : WINBIO_E_DATABASE_NO_RESULTS; }
static HRESULT WINAPI Next(PWINBIO_PIPELINE p)
{ UNREFERENCED_PARAMETER(p); return ++cursor < resultCount ? S_OK : WINBIO_E_DATABASE_NO_MORE_RECORDS; }
static HRESULT WINAPI Current(PWINBIO_PIPELINE p, PWINBIO_STORAGE_RECORD r)
{
    ROW *row = &rows[result[cursor]];
    UNREFERENCED_PARAMETER(p);
    ZeroMemory(r, sizeof(*r));
    r->Identity = &row->Identity; r->SubFactor = row->SubFactor;
    r->TemplateBlob = row->Template; r->TemplateBlobSize = row->TemplateSize;
    r->PayloadBlob = row->Payload; r->PayloadBlobSize = row->PayloadSize;
    return S_OK;
}

static PWINBIO_ENGINE_INTERFACE e;
static WINBIO_PIPELINE pipe;

static HRESULT Touch(ULONG finger)
{
    static ULONG serial;
    H0_BIR bir;
    WINBIO_REJECT_DETAIL reject = 99;
    H0MakeBir(&bir, finger, ++serial);
    return e->AcceptSampleData(&pipe, &bir.Bir, sizeof(bir), WINBIO_PURPOSE_IDENTIFY, &reject);
}

/* The service's enrolment order. */
static HRESULT Enrol(ULONG finger, WINBIO_IDENTITY *who, UCHAR *payload, SIZE_T payloadSize)
{
    WINBIO_EXTENDED_ENROLLMENT_PARAMETERS par = { sizeof(par), WINBIO_ANSI_381_POS_RH_INDEX_FINGER };
    WINBIO_EXTENDED_ENROLLMENT_STATUS st;
    WINBIO_REJECT_DETAIL reject;
    WINBIO_IDENTITY other;
    WINBIO_BIOMETRIC_SUBTYPE sub;
    BOOLEAN dup;
    PUCHAR hash; SIZE_T hashSize;
    HRESULT hr;
    ULONG i;

    CHECK(e->ClearContext(&pipe) == S_OK);
    CHECK(e->CreateEnrollment(&pipe) == S_OK);
    CHECK(e->SetEnrollmentParameters(&pipe, &par) == S_OK);
    CHECK(e->CreateEnrollment(&pipe) == WINBIO_E_INVALID_DEVICE_STATE);
    CHECK(e->CommitEnrollment(&pipe, who, 1, payload, payloadSize) == WINBIO_E_INVALID_DEVICE_STATE);
    for (i = 1; i <= H0_SAMPLES_NEEDED; i++) {
        CHECK(Touch(finger) == S_OK);
        CHECK(e->UpdateEnrollment(&pipe, &reject) == (i < H0_SAMPLES_NEEDED ? WINBIO_I_MORE_DATA : S_OK));
        CHECK(e->QueryExtendedEnrollmentStatus(&pipe, &st, sizeof(st)) == S_OK);
        CHECK(st.PercentComplete == i * 100 / H0_SAMPLES_NEEDED && st.SubFactor == par.SubFactor);
        CHECK(st.TemplateStatus == (i < H0_SAMPLES_NEEDED ? WINBIO_I_MORE_DATA : S_OK));
    }
    CHECK(e->GetEnrollmentHash(&pipe, &hash, &hashSize) == S_OK && hashSize == 20);
    CHECK(e->CheckForDuplicate(&pipe, &other, &sub, &dup) == S_OK);
    if (dup) {
        CHECK(e->DiscardEnrollment(&pipe) == S_OK);
        return WINBIO_E_DUPLICATE_ENROLLMENT;
    }
    addResult = E_FAIL; /* a failed commit must be repeatable */
    CHECK(e->CommitEnrollment(&pipe, who, par.SubFactor, payload, payloadSize) == E_FAIL);
    addResult = S_OK;
    hr = e->CommitEnrollment(&pipe, who, par.SubFactor, payload, payloadSize);
    CHECK(e->QueryExtendedEnrollmentStatus(&pipe, &st, sizeof(st)) == S_OK);
    CHECK(st.TemplateStatus == WINBIO_E_INVALID_OPERATION);
    return hr;
}

int main(void)
{
    WINBIO_STORAGE_INTERFACE storage;
    WINBIO_IDENTITY alice, bob, who;
    WINBIO_BIOMETRIC_SUBTYPE sub;
    WINBIO_REJECT_DETAIL reject;
    WINBIO_REGISTERED_FORMAT format;
    WINBIO_UUID vendor;
    WINBIO_EXTENDED_ENGINE_INFO info;
    UCHAR secret[] = "payload";
    PUCHAR payload, hash, oids;
    SIZE_T payloadSize, hashSize, n, oidSize;
    BOOLEAN match;
    H0_BIR bir;

    ZeroMemory(&storage, sizeof(storage));
    storage.AddRecord = Add; storage.QueryBySubject = BySubject; storage.QueryByContent = ByContent;
    storage.GetRecordCount = Count; storage.FirstRecord = First; storage.NextRecord = Next;
    storage.GetCurrentRecord = Current;
    pipe.StorageInterface = &storage;
    ZeroMemory(&alice, sizeof(alice)); alice.Type = WINBIO_ID_TYPE_GUID; alice.Value.TemplateGuid.Data1 = 1;
    bob = alice; bob.Value.TemplateGuid.Data1 = 2;

    CHECK(WbioQueryEngineInterface(NULL) == E_POINTER);
    CHECK(WbioQueryEngineInterface(&e) == S_OK);
    pipe.EngineInterface = e;
    CHECK(e->Version.MajorVersion == 3 && e->Type == WINBIO_ADAPTER_TYPE_ENGINE);
    {   /* no hole in the version 3 table */
        ULONG_PTR *f = (ULONG_PTR *)&e->Attach, *end = (ULONG_PTR *)&e->CreateKey;
        while (f < end) { CHECK(*f != 0); f++; }
    }
    CHECK(Touch(1) == WINBIO_E_INVALID_DEVICE_STATE); /* not attached */
    CHECK(e->Attach(&pipe) == S_OK);
    CHECK(e->Attach(&pipe) == WINBIO_E_INVALID_DEVICE_STATE);
    CHECK(e->QueryPreferredFormat(&pipe, &format, &vendor) == S_OK);
    CHECK(e->QueryIndexVectorSize(&pipe, &n) == S_OK && n == 0);
    CHECK(e->QueryHashAlgorithms(&pipe, &n, &oidSize, &oids) == S_OK && n == 1);
    CHECK(oidSize >= 2 && oids[oidSize - 1] == 0 && oids[oidSize - 2] == 0);
    CHECK(e->SetHashAlgorithm(&pipe, strlen((char *)oids) + 1, oids) == S_OK);
    CHECK(e->QueryExtendedInfo(&pipe, &info, sizeof(info)) == S_OK && info.GenericEngineCapabilities == 0);
    CHECK(e->QueryExtendedInfo(&pipe, &info, sizeof(info) - 1) == E_INVALIDARG);

    /* nobody is enrolled */
    CHECK(e->IdentifyFeatureSet(&pipe, &who, &sub, &payload, &payloadSize, &hash, &hashSize, &reject) ==
          WINBIO_E_INVALID_DEVICE_STATE);
    CHECK(Touch(1) == S_OK);
    CHECK(e->IdentifyFeatureSet(&pipe, &who, &sub, &payload, &payloadSize, &hash, &hashSize, &reject) ==
          WINBIO_E_NO_MATCH);

    CHECK(Enrol(1, &alice, secret, sizeof(secret)) == S_OK && rowCount == 1);
    CHECK(Enrol(1, &bob, secret, sizeof(secret)) == WINBIO_E_DUPLICATE_ENROLLMENT && rowCount == 1);

    /* the enrolled finger, and its payload comes back unchanged */
    CHECK(Touch(1) == S_OK);
    CHECK(e->IdentifyFeatureSet(&pipe, &who, &sub, &payload, &payloadSize, &hash, &hashSize, &reject) == S_OK);
    CHECK(memcmp(&who, &alice, sizeof(who)) == 0 && sub == WINBIO_ANSI_381_POS_RH_INDEX_FINGER);
    CHECK(payloadSize == sizeof(secret) && memcmp(payload, secret, sizeof(secret)) == 0 && hashSize == 20);
    CHECK(e->VerifyFeatureSet(&pipe, &alice, sub, &match, &payload, &payloadSize, &hash, &hashSize, &reject) == S_OK);
    CHECK(match);
    CHECK(e->VerifyFeatureSet(&pipe, &bob, sub, &match, &payload, &payloadSize, &hash, &hashSize, &reject) ==
          WINBIO_E_NO_MATCH && !match);

    /* the stranger, also after a second account has another finger */
    CHECK(Touch(2) == S_OK);
    CHECK(e->IdentifyFeatureSet(&pipe, &who, &sub, &payload, &payloadSize, &hash, &hashSize, &reject) ==
          WINBIO_E_NO_MATCH && payload == NULL && who.Type == WINBIO_ID_TYPE_NULL);
    CHECK(Enrol(2, &bob, NULL, 0) == S_OK && rowCount == 2);
    CHECK(Touch(2) == S_OK);
    CHECK(e->IdentifyFeatureSet(&pipe, &who, &sub, &payload, &payloadSize, &hash, &hashSize, &reject) == S_OK);
    CHECK(memcmp(&who, &bob, sizeof(who)) == 0 && payload == NULL && payloadSize == 0);

    /* broken samples never become a feature, and wipe the last one */
    CHECK(Touch(1) == S_OK);
    H0MakeBir(&bir, 1, 1); bir.Bir.VendorDataBlock.Offset = 0xFFFFFFF0;
    CHECK(e->AcceptSampleData(&pipe, &bir.Bir, sizeof(bir), 0, &reject) == WINBIO_E_BAD_CAPTURE);
    H0MakeBir(&bir, 3, 1);
    CHECK(e->AcceptSampleData(&pipe, &bir.Bir, sizeof(bir), 0, &reject) == WINBIO_E_BAD_CAPTURE);
    H0MakeBir(&bir, 1, 1);
    CHECK(e->AcceptSampleData(&pipe, &bir.Bir, sizeof(bir) - 1, 0, &reject) == WINBIO_E_BAD_CAPTURE);
    CHECK(e->AcceptSampleData(&pipe, &bir.Bir, 4, 0, &reject) == E_INVALIDARG);
    CHECK(e->IdentifyFeatureSet(&pipe, &who, &sub, &payload, &payloadSize, &hash, &hashSize, &reject) ==
          WINBIO_E_INVALID_DEVICE_STATE);

    CHECK(e->Detach(&pipe) == S_OK && pipe.EngineContext == NULL);
    CHECK(e->Detach(&pipe) == S_OK);
    printf(failures ? "engine: %d failure(s)\n" : "engine: ok\n", failures);
    return failures != 0;
}
