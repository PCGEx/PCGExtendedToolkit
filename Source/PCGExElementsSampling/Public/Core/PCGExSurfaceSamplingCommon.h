// Copyright 2026 Timothé Lapetite and contributors
// Released under the MIT license https://opensource.org/license/MIT/

#pragma once

#include "CoreMinimal.h"

class UPCGMetadata;
class UPCGSurfaceData;
struct FPCGExContext;

namespace PCGExDensitySampling
{
	struct FPreProjection;
}

/** What every node that samples a surface on its own grid needs: the sampling area, a lattice frame, projection scratch. */
namespace PCGExSurfaceSampling
{
	/** Sampling area of a surface in grid space, as the engine Surface Sampler finds it, overlapped with the bounding shape
	 *  when there is one. Unbounded data (a world ray hit, say) only has the bounding shape's area. */
	PCGEXELEMENTSSAMPLING_API FBox GetDomain(const UPCGSurfaceData* InSurface, const FBox& InBoundingShapeBounds);

	/** A lattice in grid space: node (I, J) sits at Origin + I * Step.X * AxisU + J * Step.Y * AxisV. */
	struct FLatticeFrame
	{
		FVector2D Origin = FVector2D::ZeroVector;
		FVector2D AxisU = FVector2D(1, 0);
		FVector2D AxisV = FVector2D(0, 1);
		FVector2D Step = FVector2D(100, 100);
	};

	/** World-aligned frame at InSpacing. With bInAlignToLandscapeVertices on a landscape, the frame of its first proxy's
	 *  vertices instead, each step rounded to a whole number of quads (at least one). */
	PCGEXELEMENTSSAMPLING_API FLatticeFrame MakeLatticeFrame(
		FPCGExContext* InContext, const UPCGSurfaceData* InSurface, const PCGExDensitySampling::FPreProjection& InPreProjection,
		double InSpacing, bool bInAlignToLandscapeVertices);

	/** Metadata for ProjectPoint to write into, holding the surface's attributes up front so projections only ever find
	 *  them. One per thread. Null when the context cannot create it. */
	PCGEXELEMENTSSAMPLING_API UPCGMetadata* CreateScratchMetadata(FPCGExContext* InContext, const UPCGSurfaceData* InSurface);

	/** Frees the scratch's attributes now instead of at the next GC, then destroys it. */
	PCGEXELEMENTSSAMPLING_API void ReleaseScratchMetadata(FPCGExContext* InContext, UPCGMetadata* InMetadata);
}
