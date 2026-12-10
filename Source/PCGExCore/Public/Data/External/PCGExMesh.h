// Copyright 2026 Timothé Lapetite and contributors
// Released under the MIT license https://opensource.org/license/MIT/

#pragma once

#include "CoreMinimal.h"
#include "UObject/SoftObjectPtr.h"
#include "PCGExMeshCommon.h"
#include "StaticMeshResources.h"
#include "Engine/StaticMesh.h"
#include "UObject/SoftObjectPath.h"

struct FPCGExGeoMeshImportDetails;
struct FStreamableHandle;
struct FPCGExContext;


struct FPCGPinProperties;

namespace PCGExMesh
{
	/* Controls the default size of the spatial grid for vertex merges. */
	static constexpr double DefaultVertexMergeHashTolerance = 0.1;

	PCGEXCORE_API
	void DeclareGeoMeshImportInputs(const FPCGExGeoMeshImportDetails& InDetails, TArray<FPCGPinProperties>& PinProperties);

	/** Orients a transform so its Up axis (+Z) points along the given normal. Degenerate normals leave the rotation untouched. */
	FORCEINLINE void AlignTransformUpToNormal(FTransform& InTransform, FVector InNormal)
	{
		if (InNormal.Normalize())
		{
			InTransform.SetRotation(FRotationMatrix::MakeFromZ(InNormal).ToQuat());
		}
	}

	struct PCGEXCORE_API FMeshData
	{
		FMeshData() = default;
		FMeshData(const UStaticMesh* InStaticMesh);

		int8 bIsValid = 0;
		int32 NumTexCoords = 0;
		FIndexArrayView Indices;
		const FStaticMeshVertexBuffers* Buffers = nullptr;
		const FPositionVertexBuffer* Positions = nullptr;
		const FColorVertexBuffer* Colors = nullptr;
		const FStaticMeshVertexBuffer* Tangents = nullptr;


		FORCEINLINE int32 NumTriangles() const
		{
			return Indices.Num() / 3;
		}

		FORCEINLINE int32 NumVertices() const
		{
			return Indices.Num();
		}

		FORCEINLINE bool HasColor() const
		{
			return Colors != nullptr;
		}

		FORCEINLINE bool HasNormals() const
		{
			return Tangents != nullptr;
		}
	};

	/** Fills the three corners of triangle InIndex. */
	using FGetTriangle = TFunctionRef<void(int32 InIndex, FVector& OutA, FVector& OutB, FVector& OutC)>;

	/**
	 * Bounds of a mesh's cross-section at a socket, in the socket's own space: Y across, Z up, X flat. The mesh is cut InDepth
	 * behind the socket; of the pieces the cut leaves across, the one the socket sits in counts, else the nearest. Invalid when
	 * the cut misses the mesh.
	 */
	PCGEXCORE_API FBox GetSectionBounds(int32 InNumTriangles, FGetTriangle InGetTriangle, const FVector& InLocation, const FQuat& InRotation, double InDepth);

	/** The same bounds for a box: all of it, as seen across and up from the socket. */
	PCGEXCORE_API FBox GetBoxSectionBounds(const FBox& InBounds, const FVector& InLocation, const FQuat& InRotation);

	/** Section of a static mesh at one of its sockets: cut just behind the socket, else taken from its box. Invalid without a mesh. */
	PCGEXCORE_API FBox GetSocketSectionBounds(const UStaticMesh* InStaticMesh, const FVector& InLocation, const FQuat& InRotation);

	class PCGEXCORE_API FGeoMesh : public TSharedFromThis<FGeoMesh>
	{
	public:
		bool bIsValid = false;
		bool bIsLoaded = false;

		TArray<FVector> Vertices;
		TArray<int32> RawIndices;

		TSet<uint64> Edges;
		TArray<FIntVector3> Triangles;
		TArray<FIntVector3> Tri_Adjacency;
		TSet<int32> HullIndices;
		TSet<uint64> HullEdges;

		EPCGExTriangulationType DesiredTriangulationType = EPCGExTriangulationType::Raw;

		FGeoMesh() = default;
		~FGeoMesh() = default;

		void MakeDual();
		void MakeHollowDual();
	};

	class PCGEXCORE_API FGeoStaticMesh : public FGeoMesh
	{
	public:
		TObjectPtr<UStaticMesh> StaticMesh;
		FVector CWTolerance = FVector(DefaultVertexMergeHashTolerance);
		bool bPreciseVertexMerge = true;

		FMeshData RawData;

		explicit FGeoStaticMesh(
			const TSoftObjectPtr<UStaticMesh>& InSoftStaticMesh,
			const FVector& InCWTolerance = FVector(DefaultVertexMergeHashTolerance),
			const bool bInPreciseVertexMerge = true);
		explicit FGeoStaticMesh(
			const FSoftObjectPath& InSoftStaticMesh,
			const FVector& InCWTolerance = FVector(DefaultVertexMergeHashTolerance),
			const bool bInPreciseVertexMerge = true);
		explicit FGeoStaticMesh(
			const FString& InSoftStaticMesh,
			const FVector& InCWTolerance = FVector(DefaultVertexMergeHashTolerance),
			const bool bInPreciseVertexMerge = true);

		void ExtractMeshSynchronous();
		void TriangulateMeshSynchronous();

		~FGeoStaticMesh();

	protected:
		TSharedPtr<FStreamableHandle> MeshHandle;
	};

	class PCGEXCORE_API FGeoStaticMeshMap : public FGeoMesh
	{
	public:
		TMap<FSoftObjectPath, int32> Map;
		TArray<TSharedPtr<FGeoStaticMesh>> GSMs;

		EPCGExTriangulationType DesiredTriangulationType = EPCGExTriangulationType::Raw;

		FVector CWTolerance = FVector(DefaultVertexMergeHashTolerance);
		bool bPreciseVertexMerge = true;

		FGeoStaticMeshMap() = default;
		~FGeoStaticMeshMap() = default;

		int32 FindOrAdd(const FSoftObjectPath& InPath);

		TSharedPtr<FGeoStaticMesh> GetMesh(const int32 Index)
		{
			return GSMs[Index];
		}
	};
}
