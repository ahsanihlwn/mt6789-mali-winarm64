/* SPDX-License-Identifier: MIT */
#ifndef MTK_FHCTL_MAILBOX_H
#define MTK_FHCTL_MAILBOX_H

#include <stdint.h>
#include "MtkClockData.h"

#define MTK_FHCTL_GET_TRANSACTION_ID 0x2005U
#define MTK_FHCTL_GENERAL_DFS        0x1006U
#define MTK_MFG_POSTDIV_ADDRESS      0x1000C26CU
#define MTK_MFG_POSTDIV_BYTES        4U

/* Name, physical base, length, and Memory32Fixed write permission. */
#define MTK_FHCTL_RESOURCES(Resource) \
  Resource (Tx, MTK_FHCTL_TX, 4U * MTK_FHCTL_TX_WORDS, 1) \
  Resource (Rx, MTK_FHCTL_RX, 4U, 0) \
  Resource (Send, MTK_FHCTL_SEND, 4U, 0) \
  Resource (Set, MTK_FHCTL_SET, 4U, 1) \
  Resource (Clear, MTK_FHCTL_CLEAR, 4U, 1) \
  Resource (Receive, MTK_FHCTL_RECEIVE, 4U, 0)

typedef struct {
  const void *Context;
  uint32_t (*Read)(const void *Context, uint32_t Address);
  void (*Write)(const void *Context, uint32_t Address, uint32_t Value);
  void (*Stall)(const void *Context, uint32_t Microseconds);
} MTK_FHCTL_IO;

typedef enum {
  MtkFhctlOk,
  MtkFhctlBusy,
  MtkFhctlIoError,
  MtkFhctlTimeout
} MTK_FHCTL_RESULT;

static inline MTK_FHCTL_RESULT
MtkFhctlSubmit (
  const MTK_FHCTL_IO *Io, const uint32_t Request[MTK_FHCTL_TX_WORDS]
  )
{
  uint32_t Send = Io->Read (Io->Context, MTK_FHCTL_SEND);
  uint32_t Receive = Io->Read (Io->Context, MTK_FHCTL_RECEIVE);

  if (Send == UINT32_MAX || Receive == UINT32_MAX) {
    return MtkFhctlIoError;
  }
  if ((Send & MTK_FHCTL_TX_MASK) != 0 || (Receive & MTK_FHCTL_RX_MASK) != 0) {
    return MtkFhctlBusy;
  }

  for (uint32_t Word = 0; Word < MTK_FHCTL_TX_WORDS; ++Word) {
    Io->Write (Io->Context, MTK_FHCTL_TX + Word * 4U, Request[Word]);
  }
  Io->Write (Io->Context, MTK_FHCTL_SET, MTK_FHCTL_TX_MASK);
  return MtkFhctlOk;
}

static inline MTK_FHCTL_RESULT
MtkFhctlTryReceive (const MTK_FHCTL_IO *Io, uint32_t *Response)
{
  const uint32_t Send = Io->Read (Io->Context, MTK_FHCTL_SEND);
  const uint32_t Receive = Io->Read (Io->Context, MTK_FHCTL_RECEIVE);
  if (Send == UINT32_MAX || Receive == UINT32_MAX) {
    return MtkFhctlIoError;
  }
  if ((Send & MTK_FHCTL_TX_MASK) != 0 || (Receive & MTK_FHCTL_RX_MASK) == 0) {
    return MtkFhctlBusy;
  }
  const uint32_t Reply = Io->Read (Io->Context, MTK_FHCTL_RX);
  Io->Write (Io->Context, MTK_FHCTL_CLEAR, MTK_FHCTL_RX_MASK);
  if (Reply > UINT8_MAX || (Io->Read (Io->Context, MTK_FHCTL_RECEIVE) & MTK_FHCTL_RX_MASK) != 0) {
    return MtkFhctlIoError;
  }
  *Response = Reply;
  return MtkFhctlOk;
}

static inline MTK_FHCTL_RESULT
MtkFhctlWait (const MTK_FHCTL_IO *Io, uint32_t *Response)
{
  for (uint32_t Poll = 0; Poll < 1000U; ++Poll) {
    const MTK_FHCTL_RESULT Result = MtkFhctlTryReceive (Io, Response);
    if (Result != MtkFhctlBusy) {
      return Result;
    }
    Io->Stall (Io->Context, 10U);
  }
  return MtkFhctlTimeout;
}

static inline MTK_FHCTL_RESULT
MtkFhctlExchange (
  const MTK_FHCTL_IO *Io, const uint32_t Request[MTK_FHCTL_TX_WORDS],
  uint32_t *Response
  )
{
  const MTK_FHCTL_RESULT Result = MtkFhctlSubmit (Io, Request);
  return Result == MtkFhctlOk ? MtkFhctlWait (Io, Response) : Result;
}

#endif
