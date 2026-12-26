#include "render_paging.h"

int AdmissionPagingFenceCanSubmit(unsigned int LastSubmitted,
                                  unsigned int Candidate,
                                  unsigned int Resubmission) {
  unsigned int distance;
  if (Candidate == 0u || Resubmission > 1u)
    return 0;
  if (Resubmission != 0u)
    return LastSubmitted != 0u && Candidate == LastSubmitted;
  if (LastSubmitted == 0u)
    return 1;
  distance = Candidate - LastSubmitted;
  return distance != 0u && distance < 0x80000000u;
}

int AdmissionPagingContiguousRun(const ADMISSION_PAGING_RECORD *Record) {
  return (Record->Kind == AdmissionPagingVirtualFill ||
          Record->Kind == AdmissionPagingVirtualTransfer) &&
      (Record->DestinationSegment == 0u ||
       ADMISSION_PAGING_MEMORY_SEGMENT(Record->DestinationSegment)) &&
      (Record->Kind != AdmissionPagingVirtualTransfer ||
       (Record->SourceSegment == 0u ||
        ADMISSION_PAGING_MEMORY_SEGMENT(Record->SourceSegment)));
}

int AdmissionPagingPoolDirection(const ADMISSION_PAGING_RECORD *Record) {
  if (Record->Kind != AdmissionPagingVirtualTransfer) return 0;
  if (Record->SourceSegment == ADMISSION_PAGING_POOL_SEGMENT)
    return ADMISSION_PAGING_MEMORY_SEGMENT(Record->DestinationSegment) ? 0 : -1;
  return Record->DestinationSegment == ADMISSION_PAGING_POOL_SEGMENT &&
      !ADMISSION_PAGING_MEMORY_SEGMENT(Record->SourceSegment);
}

int AdmissionPagingRecordsValid(const ADMISSION_PAGING_RECORD *Records,
                                unsigned int RecordCount,
                                unsigned int MaximumRecords,
                                unsigned int DmaBytes) {
  unsigned int index;
  if (Records == (const ADMISSION_PAGING_RECORD *)0 || RecordCount == 0u ||
      MaximumRecords == 0u || RecordCount > MaximumRecords ||
      RecordCount > 0xffffffffu / sizeof(ADMISSION_PAGING_MARKER) ||
      DmaBytes != RecordCount * sizeof(ADMISSION_PAGING_MARKER))
    return 0;
  for (index = 0u; index < RecordCount; ++index) {
    if (Records[index].Header.Magic != ADMISSION_PAGING_MAGIC ||
        Records[index].Header.Version != ADMISSION_PAGING_VERSION ||
        Records[index].Header.RecordBytes != sizeof(Records[index]) ||
        Records[index].Header.Reserved != 0u ||
        Records[index].Kind > AdmissionPagingMonitoredFence)
      return 0;
    if (Records[index].Kind == AdmissionPagingPhysical) {
      if (Records[index].Plan.Kind < AppleAgxPhysicalPagingUpload ||
          Records[index].Plan.Kind > AppleAgxPhysicalPagingDiscard)
        return 0;
    } else if (Records[index].Bytes == 0u ||
               Records[index].Bytes > ADMISSION_PAGING_LOCAL_RUN_MAX ||
               (!AdmissionPagingContiguousRun(&Records[index]) &&
                (Records[index].Bytes > 0x1000u ||
                 (Records[index].Kind == AdmissionPagingVirtualTransfer &&
                  (Records[index].SourceIpa & 0xfffu) +
                      Records[index].Bytes > 0x1000u) ||
                 (Records[index].DestinationIpa & 0xfffu) +
                     Records[index].Bytes > 0x1000u)) ||
               (Records[index].Kind == AdmissionPagingMonitoredFence ?
                    Records[index].PatternOffset >=
                        sizeof(Records[index].FenceValue) ||
                    Records[index].Bytes >
                        sizeof(Records[index].FenceValue) -
                            Records[index].PatternOffset :
                    Records[index].PatternOffset > 3u) ||
               Records[index].DestinationSegment > ADMISSION_PAGING_POOL_SEGMENT ||
               Records[index].SourceSegment > ADMISSION_PAGING_POOL_SEGMENT)
      return 0;
  }
  return 1;
}
