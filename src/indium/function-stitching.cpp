// Copyright (C) 2026 Lubos Dolezel

#include <indium/device.private.hpp>
#include <indium/function-stitching.hpp>
#include <indium/library.private.hpp>
#include <iridium/function-stitching.hpp>

#include <stdexcept>

std::shared_ptr<Indium::Library> Indium::newStitchedLibrary(const std::shared_ptr<Device>& device,
	const std::vector<std::shared_ptr<Function>>& functions, const std::vector<StitchingGraph>& graphs,
	std::string* errorMessage) {
	try {
		auto privateDevice = std::dynamic_pointer_cast<PrivateDevice>(device);
		if (!privateDevice) throw std::invalid_argument("No Indium device for the stitched library");

		std::vector<Iridium::LinkedFunction> inputs;
		for (const auto& function: functions) {
			auto candidate = std::dynamic_pointer_cast<PrivateFunction>(function);
			if (!candidate || candidate->library()->device() != device)
				throw std::invalid_argument("A stitching function belongs to a different device");
			if (candidate->library()->stitchedAir().count(candidate->name()))
				throw std::invalid_argument("The function " + candidate->name() +
					" is a stitched function, which cannot be stitched again");
			const auto& air = candidate->library()->air();
			if (!air)
				throw std::invalid_argument("Source function " + candidate->name() +
					" cannot be stitched by the AIR linker");
			inputs.push_back({ air->data(), air->size(), candidate->name() });
		}

		auto air = Iridium::stitchAIR(inputs, graphs);
		PrivateLibrary::FunctionInfoMap infos;
		for (const auto& graph: graphs) infos[graph.name].functionType = FunctionType::Visible;
		auto library = std::make_shared<PrivateLibrary>(privateDevice, nullptr, 0, std::move(infos));
		library->setStitchedAir(std::move(air));
		return library;
	} catch (const std::exception& error) {
		if (errorMessage) *errorMessage = error.what();
		return nullptr;
	}
}
