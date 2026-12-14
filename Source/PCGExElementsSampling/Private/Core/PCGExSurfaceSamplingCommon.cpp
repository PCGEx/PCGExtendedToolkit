// Copyright 2026 Timothé Lapetite and contributors
// Released under the MIT license https://opensource.org/license/MIT/

#include "Core/PCGExSurfaceSamplingCommon.h"

#include "LandscapeProxy.h"
#include "Containers/PCGExManagedObjects.h"
#include "Core/PCGExContext.h"
#include "Core/PCGExDensitySampling.h"
#include "Data/PCGBasePointData.h"
#include "Data/PCGLandscapeData.h"
#include "Data/PCGSurfaceData.h"
#include "Helpers/PCGHelpers.h"
#include "Metadata/PCGMetadata.h"

namespace PCGExSurfaceSampling
{
	FBox GetDomain(const UPCGSurfaceData* InSurface, const FBox& InBoundingShapeBounds)
	{
		FBox Domain = InSurface->GetLocalBounds();
		if (Domain.IsValid)
		{
			Domain = Domain.TransformBy(InSurface->GetTransform());
		}
		else if (InSurface->IsBounded())
		{
			Domain = InSurface->GetBounds();
		}
		else
		{
			return InBoundingShapeBounds;
		}

		return InBoundingShapeBounds.IsValid ? PCGHelpers::OverlapBounds(Domain, InBoundingShapeBounds) : Domain;
	}

	FLatticeFrame MakeLatticeFrame(
		FPCGExContext* InContext, const UPCGSurfaceData* InSurface, const PCGExDensitySampling::FPreProjection& InPreProjection,
		const double InSpacing, const bool bInAlignToLandscapeVertices)
	{
		FLatticeFrame Frame;
		Frame.Step = FVector2D(InSpacing, InSpacing);

		if (!bInAlignToLandscapeVertices)
		{
			return Frame;
		}

		const UPCGLandscapeData* LandscapeData = Cast<UPCGLandscapeData>(InSurface);
		const ALandscapeProxy* Proxy = LandscapeData && !LandscapeData->Landscapes.IsEmpty() ? InContext->ResolveObject_AnyThreadTpl(LandscapeData->Landscapes[0]) : nullptr;
		if (!Proxy)
		{
			return Frame;
		}

		// Vertex (I, J) of the landscape sits at LandscapeActorToWorld applied to (I, J, 0): scale is the quad size.
		const FTransform LandscapeTransform = Proxy->LandscapeActorToWorld();
		const FVector Scale = LandscapeTransform.GetScale3D();
		if (Scale.X <= UE_KINDA_SMALL_NUMBER || Scale.Y <= UE_KINDA_SMALL_NUMBER)
		{
			return Frame;
		}

		FVector Origin = LandscapeTransform.GetLocation();
		FVector AxisX = LandscapeTransform.GetUnitAxis(EAxis::X);
		FVector AxisY = LandscapeTransform.GetUnitAxis(EAxis::Y);
		if (InPreProjection.bNeedsLocalTransformation)
		{
			// Nodes reach a tilted surface through the pre-projection, so the vertex frame is taken back through its inverse.
			Origin = InPreProjection.Transform.InverseTransformPosition(Origin);
			AxisX = InPreProjection.Transform.InverseTransformVector(AxisX);
			AxisY = InPreProjection.Transform.InverseTransformVector(AxisY);
		}

		Frame.Origin = FVector2D(Origin);
		Frame.AxisU = FVector2D(AxisX).GetSafeNormal();
		Frame.AxisV = FVector2D(AxisY).GetSafeNormal();
		Frame.Step = FVector2D(
			Scale.X * FMath::Max(1.0, FMath::RoundToDouble(InSpacing / Scale.X)),
			Scale.Y * FMath::Max(1.0, FMath::RoundToDouble(InSpacing / Scale.Y)));

		return Frame;
	}

	UPCGMetadata* CreateScratchMetadata(FPCGExContext* InContext, const UPCGSurfaceData* InSurface)
	{
		UPCGMetadata* Metadata = InContext->ManagedObjects->New<UPCGMetadata>();
		if (!Metadata)
		{
			return nullptr;
		}

		Metadata->SetupDomainsFromPCGDataType<UPCGBasePointData>();
		InSurface->InitializeTargetMetadata(FPCGInitializeFromDataParams(InSurface), Metadata);
		return Metadata;
	}

	void ReleaseScratchMetadata(FPCGExContext* InContext, UPCGMetadata* InMetadata)
	{
		// Destroy only un-roots: deleting the attributes is what frees the projected values now.
		TArray<FPCGAttributeIdentifier> Identifiers;
		TArray<EPCGMetadataTypes> Types;
		InMetadata->GetAllAttributes(Identifiers, Types);
		for (const FPCGAttributeIdentifier& Identifier : Identifiers)
		{
			InMetadata->DeleteAttribute(Identifier);
		}

		InContext->ManagedObjects->Destroy(InMetadata);
	}
}
