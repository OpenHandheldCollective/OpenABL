/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (C) 2026-present Open Handheld Collective
 *   https://github.com/OpenHandheldCollective
 */

/**
  Host tests for the firmware update checks: Core/Sha2, Core/AblImage and
  Core/FwUpdate, on synthetic signed images. Run with "make test".
*/

#include <stdio.h>
#include <string.h>

#include "Base/Buffer.h"
#include "Base/Memory.h"
#include "Base/Text.h"
#include "Core/AblImage.h"
#include "Core/FwUpdate.h"
#include "Core/Sha2.h"

STATIC UINTN mFailed;
STATIC UINTN mRun;

#define CHECK(Cond)                                              \
  do {                                                           \
    mRun++;                                                      \
    if (!(Cond)) {                                               \
      mFailed++;                                                 \
      fprintf (stderr, "%s:%d: %s\n", __FILE__, __LINE__, #Cond); \
    }                                                            \
  } while (0)

STATIC VOID
Hex (
  IN CONST UINT8 *Bytes,
  IN UINTN        Size,
  OUT CHAR8      *Out
)
{
  for (UINTN Index = 0; Index < Size; Index++) {
    sprintf (Out + 2 * Index, "%02x", Bytes[Index]);
  }
}

// Digests from Python's hashlib of bytes i % 251.
STATIC CONST struct {
  UINTN        Size;
  CONST CHAR8 *Sha256;
  CONST CHAR8 *Sha384;
} mVectors[] = {
  {0, "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855",
   "38b060a751ac96384cd9327eb1b1e36a21fdb71114be0743"
   "4c0cc7bf63f6e1da274edebfe76f65fbd51ad2f14898b95b"},
  {1, "6e340b9cffb37a989ca544e6bb780a2c78901d3fb33738768511a30617afa01d",
   "bec021b4f368e3069134e012c2b4307083d3a9bdd206e24e"
   "5f0d86e13d6636655933ec2b413465966817a9c208a11717"},
  {55, "463eb28e72f82e0a96c0a4cc53690c571281131f672aa229e0d45ae59b598b59",
   "dcedb6b590edb4efa849c801e6b6490657a5c1e64f69269f"
   "5f63c9267f6223de24cea7aaa6b267d9bcecc15147b6c875"},
  {56, "da2ae4d6b36748f2a318f23e7ab1dfdf45acdc9d049bd80e59de82a60895f562",
   "7b9132d597b8873ad55bbc30f18ed3f2c9f340e7de69fb57"
   "74056c71a06d9bc2b14137e9e1c68b6b645fed28b188249d"},
  {63, "29af2686fd53374a36b0846694cc342177e428d1647515f078784d69cdb9e488",
   "dd66b519f51a925814407a449c60b34c553d7652d41783ee"
   "903a810a4c9f833b8181c91c7f12283eacd6a5f8a2639ddf"},
  {64, "fdeab9acf3710362bd2658cdc9a29e8f9c757fcf9811603a8c447cd1d9151108",
   "9f2c9eb7116b3d7a4ba84a74a4d4eff8a5efcf54b6d7b662"
   "693c38577914c73a214766f0a175339bb0895a863824fc0a"},
  {111, "60780e9451bdc43cf4530ffc95cbb0c4eb24dae2c39f55f334d679e076c08065",
   "f5f9fe110d809d34029de262a01b208356caec6e054c7f92"
   "6b2591f6c9780579d4b59f5578c6f531a84f158a33660cef"},
  {112, "09373f127d34e61dbbaa8bc4499c87074f2ddb10e1b465f506d7d70a15011979",
   "33ba080ec0ccb378e4e95fed3b26c23aa1a280476e007519"
   "ee47f60cd9c5c8a65d627259a9aa2fd33ca06d3c14ee5548"},
  {127, "92ca0fa6651ee2f97b884b7246a562fa71250fedefe5ebf270d31c546bfea976",
   "d5fcfe2fcf6b3ef375ede37c8123d9b78065fecc1d55197e"
   "2f7721e6e9a93d0ba4d7fd15f9b96dea2744df24141ba2ef"},
  {128, "471fb943aa23c511f6f72f8d1652d9c880cfa392ad80503120547703e56a2be5",
   "ca2385773319124534111a36d0581fc3f00815e907034b90"
   "cff9c3a861e126a741d5dfcff65a417b6d7296863ac0ec17"},
  {1000, "4e4c294b331f7a2099a379bec34b9f9fc03dc46ab465d998f4d683da53487e6d",
   "7a2f8c7f12344964a13cb9260492b845e56615d6152b9eb9"
   "e54b580fc88405e64f31813bfda10de2a642fdf1676c61b4"},
};

STATIC VOID
TestSha2 (VOID)
{
  STATIC UINT8 Data[1000];
  UINT8        Digest[SHA384_SIZE];
  CHAR8        Text[2 * SHA384_SIZE + 1];

  for (UINTN Index = 0; Index < sizeof (Data); Index++) {
    Data[Index] = (UINT8)(Index % 251);
  }
  for (UINTN Index = 0; Index < sizeof (mVectors) / sizeof (mVectors[0]);
       Index++) {
    Sha256 (Data, mVectors[Index].Size, Digest);
    Hex (Digest, SHA256_SIZE, Text);
    CHECK (strcmp (Text, mVectors[Index].Sha256) == 0);
    Sha384 (Data, mVectors[Index].Size, Digest);
    Hex (Digest, SHA384_SIZE, Text);
    CHECK (strcmp (Text, mVectors[Index].Sha384) == 0);
  }
}

// A synthetic signed ABL: ELF64, a NULL segment for the headers, the hash
// segment, and one loadable segment holding the payload and the tag.
#define IMAGE_SIZE   0x3000
#define HASH_AT      0x1000
#define LOAD_AT      0x2000
#define LOAD_SIZE    0x400
#define PH_COUNT     3
#define HEADERS_SIZE (64 + PH_COUNT * 56)

typedef struct {
  UINT32       Mbn;
  CONST CHAR8 *Chipset;
  CONST CHAR8 *Version;
  UINT8        Fill;
  UINTN        Tags;
  UINT32       SoftwareId;
} IMAGE_SPEC;

STATIC VOID
Put32 (
  OUT UINT8 *P,
  IN UINT32  V
)
{
  WriteLe32 (P, V);
}

STATIC VOID
Put64 (
  OUT UINT8 *P,
  IN UINT64  V
)
{
  WriteLe32 (P, (UINT32)V);
  WriteLe32 (P + 4, (UINT32)(V >> 32));
}

STATIC VOID
Phdr (
  OUT UINT8 *Image,
  IN UINTN   Index,
  IN UINT32  Type,
  IN UINT32  Flags,
  IN UINT64  Offset,
  IN UINT64  Size
)
{
  UINT8 *P = Image + 64 + Index * 56;

  Put32 (P, Type);
  Put32 (P + 4, Flags);
  Put64 (P + 8, Offset);
  Put64 (P + 32, Size);
}

STATIC VOID
MakeImage (
  IN CONST IMAGE_SPEC *Spec,
  OUT UINT8            Image[IMAGE_SIZE]
)
{
  UINTN  Digest = Spec->Mbn >= 6 ? SHA384_SIZE : SHA256_SIZE;
  UINTN  TableAt;
  UINTN  HashSize;
  UINT8 *Hash = Image + HASH_AT;

  memset (Image, 0, IMAGE_SIZE);
  memcpy (Image, "\177ELF", 4);
  Image[4] = 2;
  Image[5] = 1;
  Image[6] = 1;
  WriteLe16 (Image + 18, 0xB7);
  Put64 (Image + 32, 64);
  WriteLe16 (Image + 54, 56);
  WriteLe16 (Image + 56, PH_COUNT);
  for (UINTN Index = 0; Index < LOAD_SIZE; Index++) {
    Image[LOAD_AT + Index] = (UINT8)(Spec->Fill + Index);
  }
  for (UINTN Index = 0; Index < Spec->Tags; Index++) {
    UINT8 *Tag = Image + LOAD_AT + 0x100 + Index * 0x80;

    memset (Tag, 0, 40);
    memcpy (Tag, "OABLIMG1", 8);
    memcpy (Tag + 8, Spec->Chipset, strlen (Spec->Chipset));
    memcpy (Tag + 24, Spec->Version, strlen (Spec->Version));
  }
  Put32 (Hash + 4, Spec->Mbn);
  if (Spec->Mbn == 7) {
    Put32 (Hash + 8, 24);
    Put32 (Hash + 48, Spec->SoftwareId);
    Put32 (Hash + 56, 3);
    Put32 (Hash + 32, 256);
    TableAt = 40 + 24;
  } else {
    Put32 (Hash + 28, 256);
    TableAt = Spec->Mbn == 6 ? 48 : 40;
  }
  Put32 (Hash + 20, (UINT32)(PH_COUNT * Digest));
  HashSize = TableAt + PH_COUNT * Digest;
  Phdr (Image, 0, 0, 0x07000000, 0, HEADERS_SIZE);
  Phdr (Image, 1, 0, 0x02200000, HASH_AT, HashSize);
  Phdr (Image, 2, 1, 0x80000007, LOAD_AT, LOAD_SIZE);
  if (Digest == SHA384_SIZE) {
    Sha384 (Image, HEADERS_SIZE, Hash + TableAt);
    Sha384 (Image + LOAD_AT, LOAD_SIZE, Hash + TableAt + 2 * Digest);
  } else {
    Sha256 (Image, HEADERS_SIZE, Hash + TableAt);
    Sha256 (Image + LOAD_AT, LOAD_SIZE, Hash + TableAt + 2 * Digest);
  }
}

STATIC UINT8 mStaged[IMAGE_SIZE];
STATIC UINT8 mInstalled[IMAGE_SIZE];

STATIC ABL_IMAGE_RESULT
ReadStaged (
  IN BOOLEAN     CheckDigests,
  OUT ABL_IMAGE *Image,
  OUT UINT32    *Bad OPTIONAL
)
{
  return AblImageRead (mStaged, IMAGE_SIZE, CheckDigests, Image, Bad);
}

STATIC VOID
TestAblImage (VOID)
{
  IMAGE_SPEC Spec = {7, "SM8750", "1.5", 1, 1, 0x1C};
  ABL_IMAGE  Image;
  UINT32     Bad = 0;

  MakeImage (&Spec, mStaged);
  CHECK (ReadStaged (TRUE, &Image, &Bad) == ABL_IMAGE_OK);
  CHECK (Image.MbnVersion == 7 && Image.DigestSize == SHA384_SIZE);
  CHECK (Image.SoftwareId == 0x1C && Image.SignatureSize == 256);
  CHECK (strcmp (Image.Chipset, "SM8750") == 0);
  CHECK (strcmp (Image.Version, "1.5") == 0);
  CHECK (Image.Size == LOAD_AT + LOAD_SIZE);

  // A whole partition: zeros past the image are fine.
  CHECK (ReadStaged (TRUE, &Image, NULL) == ABL_IMAGE_OK);

  mStaged[LOAD_AT + 3] ^= 1;
  CHECK (ReadStaged (TRUE, &Image, &Bad) == ABL_IMAGE_BAD_DIGEST);
  CHECK (Bad == 2);
  // Unchecked reads still find the tag.
  CHECK (ReadStaged (FALSE, &Image, NULL) == ABL_IMAGE_OK);

  Spec.Tags = 0;
  MakeImage (&Spec, mStaged);
  CHECK (ReadStaged (TRUE, &Image, NULL) == ABL_IMAGE_OK);
  CHECK (Image.Chipset[0] == '\0');

  Spec.Tags = 2;
  MakeImage (&Spec, mStaged);
  CHECK (ReadStaged (TRUE, &Image, NULL) == ABL_IMAGE_BAD_TAG);

  Spec.Tags = 1;
  Spec.Mbn  = 6;
  MakeImage (&Spec, mStaged);
  CHECK (ReadStaged (TRUE, &Image, NULL) == ABL_IMAGE_OK);
  CHECK (Image.MbnVersion == 6);

  Spec.Mbn = 5;
  MakeImage (&Spec, mStaged);
  CHECK (ReadStaged (TRUE, &Image, NULL) == ABL_IMAGE_OK);
  CHECK (Image.DigestSize == SHA256_SIZE);

  CHECK (
    AblImageRead ((CONST UINT8 *)"not an elf", 10, TRUE, &Image, NULL) ==
    ABL_IMAGE_NOT_ELF
  );
}

STATIC VOID
TestSha256Line (VOID)
{
  UINT8 Want[SHA256_SIZE];
  UINT8 Digest[SHA256_SIZE];
  CHAR8 Text[256];
  CHAR8 Line[2 * SHA256_SIZE + 1];

  Sha256 ((CONST UINT8 *)"abc", 3, Want);
  Hex (Want, SHA256_SIZE, Line);

  snprintf (Text, sizeof (Text), "%s  abl.elf\n", Line);
  CHECK (FwUpdateSha256Line (TextOf (Text), "abl.elf", Digest));
  CHECK (memcmp (Digest, Want, SHA256_SIZE) == 0);
  // FAT names aren't case sensitive.
  CHECK (FwUpdateSha256Line (TextOf (Text), "ABL.ELF", Digest));
  snprintf (Text, sizeof (Text), "%s *dir/abl.elf\r\n", Line);
  CHECK (FwUpdateSha256Line (TextOf (Text), "abl.elf", Digest));
  snprintf (Text, sizeof (Text), "%s\n", Line);
  CHECK (FwUpdateSha256Line (TextOf (Text), "abl.elf", Digest));
  // Not on the first line.
  snprintf (
    Text, sizeof (Text),
    "0000000000000000000000000000000000000000000000000000000000000000  "
    "other.elf\n%s  abl.elf\n",
    Line
  );
  CHECK (FwUpdateSha256Line (TextOf (Text), "abl.elf", Digest));
  CHECK (memcmp (Digest, Want, SHA256_SIZE) == 0);
  snprintf (Text, sizeof (Text), "%s  other.elf\n", Line);
  CHECK (!FwUpdateSha256Line (TextOf (Text), "abl.elf", Digest));
  CHECK (!FwUpdateSha256Line (TextOf ("zz  abl.elf\n"), "abl.elf", Digest));
}

STATIC CHAR8 mSha256[128];

STATIC FW_UPDATE_INPUT
Input (VOID)
{
  UINT8 Digest[SHA256_SIZE];
  CHAR8 Line[2 * SHA256_SIZE + 1];

  Sha256 (mStaged, IMAGE_SIZE, Digest);
  Hex (Digest, SHA256_SIZE, Line);
  snprintf (mSha256, sizeof (mSha256), "%s  abl.elf\n", Line);
  return (FW_UPDATE_INPUT){
    .Staged        = BytesOf (mStaged, IMAGE_SIZE),
    .Name          = "abl.elf",
    .Sha256        = TextOf (mSha256),
    .Installed     = BytesOf (mInstalled, IMAGE_SIZE),
    .PartitionSize = 1 << 20,
  };
}

STATIC VOID
TestFwUpdateCheck (VOID)
{
  IMAGE_SPEC      Old = {7, "SM8750", "1.4", 1, 1, 0x1C};
  IMAGE_SPEC      New = {7, "SM8750", "1.5", 2, 1, 0x1C};
  FW_UPDATE_INPUT In;
  FW_UPDATE_CHECK Check;

  MakeImage (&Old, mInstalled);

  MakeImage (&New, mStaged);
  In = Input ();
  FwUpdateCheck (&In, &Check);
  CHECK (Check.Status == FW_UPDATE_SUCCESS && !Check.AlreadyInstalled);
  CHECK (Check.Version == (1u << 16 | 5));

  // The same image.
  MakeImage (&Old, mStaged);
  In = Input ();
  FwUpdateCheck (&In, &Check);
  CHECK (Check.Status == FW_UPDATE_SUCCESS && Check.AlreadyInstalled);

  // Older versions install too.
  New.Version = "1.3";
  MakeImage (&New, mStaged);
  In = Input ();
  FwUpdateCheck (&In, &Check);
  CHECK (Check.Status == FW_UPDATE_SUCCESS && !Check.AlreadyInstalled);
  CHECK (Check.Version == (1u << 16 | 3));
  New.Version = "1.5";

  // Another chipset's build with the same MBN version.
  New.Chipset = "SM8650";
  MakeImage (&New, mStaged);
  In = Input ();
  FwUpdateCheck (&In, &Check);
  CHECK (Check.Status == FW_UPDATE_ERROR_FORMAT);
  CHECK (strstr (Check.Why, "built for SM8650, not SM8750") != NULL);
  New.Chipset = "SM8750";

  // Another MBN version, even with the same chipset name.
  New.Mbn = 6;
  MakeImage (&New, mStaged);
  In = Input ();
  FwUpdateCheck (&In, &Check);
  CHECK (Check.Status == FW_UPDATE_ERROR_FORMAT);
  New.Mbn = 7;

  // Another software id.
  New.SoftwareId = 0x1D;
  MakeImage (&New, mStaged);
  In = Input ();
  FwUpdateCheck (&In, &Check);
  CHECK (Check.Status == FW_UPDATE_ERROR_FORMAT);
  New.SoftwareId = 0x1C;

  // No tag.
  New.Tags = 0;
  MakeImage (&New, mStaged);
  In = Input ();
  FwUpdateCheck (&In, &Check);
  CHECK (Check.Status == FW_UPDATE_ERROR_FORMAT);
  New.Tags = 1;

  // Damaged after staging: the version is still recorded for the ESRT.
  MakeImage (&New, mStaged);
  In = Input ();
  mStaged[LOAD_AT + 0x300] ^= 1;
  FwUpdateCheck (&In, &Check);
  CHECK (Check.Status == FW_UPDATE_ERROR_AUTH);
  CHECK (Check.Version == (1u << 16 | 5));

  // No .sha256.
  MakeImage (&New, mStaged);
  In        = Input ();
  In.Sha256 = TextOf ("");
  FwUpdateCheck (&In, &Check);
  CHECK (Check.Status == FW_UPDATE_ERROR_AUTH);
  CHECK (Check.Version == (1u << 16 | 5));

  // A segment digest that doesn't match, with a .sha256 made for it.
  MakeImage (&New, mStaged);
  mStaged[LOAD_AT + 0x10] ^= 1;
  In = Input ();
  FwUpdateCheck (&In, &Check);
  CHECK (Check.Status == FW_UPDATE_ERROR_FORMAT);
  CHECK (Check.Version == (1u << 16 | 5));

  // Too large for the partition.
  MakeImage (&New, mStaged);
  In               = Input ();
  In.PartitionSize = IMAGE_SIZE - 1;
  FwUpdateCheck (&In, &Check);
  CHECK (Check.Status == FW_UPDATE_ERROR_RESOURCES);

  // The installed ABL has no tag.
  Old.Tags = 0;
  MakeImage (&Old, mInstalled);
  MakeImage (&New, mStaged);
  In = Input ();
  FwUpdateCheck (&In, &Check);
  CHECK (Check.Status == FW_UPDATE_ERROR_UNSUCCESSFUL);
}

int
main (VOID)
{
  TestSha2 ();
  TestAblImage ();
  TestSha256Line ();
  TestFwUpdateCheck ();
  printf ("%zu checks, %zu failed\n", (size_t)mRun, (size_t)mFailed);
  return mFailed ? 1 : 0;
}
