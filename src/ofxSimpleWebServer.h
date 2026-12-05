//
//  ofxSimpleWebServer.h
//  SensorData
//
//  Created by Oriol Ferrer Mesià on 30/10/2020.
//
//

#pragma once
#include "ofMain.h"
#include <Poco/Net/HTTPServer.h>
#include <Poco/Net/HTTPRequestHandler.h>
#include <atomic>
#include <condition_variable>
#include <memory>
#include <mutex>

class ofxSimpleWebServer{

public:
	
	ofxSimpleWebServer();
	~ofxSimpleWebServer();

	void setup(int port, int maxThreads);

	void startServer();
	// Call outside a request callback. Waits for active requests and cannot be restarted.
	void stopServer();

	int getNumCurrentRequests();
	string getStats();

	struct WebRequestAction{
		Poco::Net::HTTPServerRequest & request;
		Poco::Net::HTTPServerResponse & response;
		ofxSimpleWebServer * server;
	};

	class RequestEvent : private ofEvent<WebRequestAction>{
		using Event = ofEvent<WebRequestAction>;

	public:
		using Event::add;
		using Event::remove;
		using Event::newListener;

		void enable();
		void disable();
		bool isEnabled() const;
		std::size_t size() const;
		bool didNotify();
		bool notify(const void* sender, WebRequestAction& action);
	};

	// Listeners run one at a time on Poco's worker threads.
	RequestEvent& getRequestEvent();

private:

	struct Stats{
		int currentThreads;
		int maxThreads;
		Poco::Int64 totalConnections;
		int currentConnections;
		int maxConcurrentConnections;
		int queuedConnections;
		int refusedConnections;
	};

	Stats readLiveStats() const;

	enum class State { unconfigured, ready, running, stopping, stopped };
	std::mutex lifecycleMutex;
	std::condition_variable lifecycleChanged;
	State state = State::unconfigured;
	Stats stoppedStats{};

protected:

	struct SharedData{
		std::atomic<int> numCurrentRequests{0};
		bool shouldLog = false;
		RequestEvent eventWebRequest;
		ofxSimpleWebServer * server = nullptr;
	};

	// Destroy the server before its pool, and keep the handler data alive for both.
	SharedData sharedData;
	std::unique_ptr<Poco::ThreadPool> threadPool;
	std::unique_ptr<Poco::Net::HTTPServer> webServer;
	int numRequests = 0;
	int port = 0;
	int maxThreads;

	///////////////////////////////////////////////// Internal Server subclassing - Poco
	// all of this is just to be able to pass down params to each http request

	class RequestHandler : public Poco::Net::HTTPRequestHandler {
	public:
		RequestHandler(SharedData * data);
		virtual void handleRequest(Poco::Net::HTTPServerRequest &req, Poco::Net::HTTPServerResponse &resp);
	protected:
		SharedData * data;
	};


	/////////////////////////////////////////////////

	class RequestHandlerFactory: public Poco::Net::HTTPRequestHandlerFactory{
	public:
		RequestHandlerFactory(SharedData * data);
		Poco::Net::HTTPRequestHandler* createRequestHandler(const Poco::Net::HTTPServerRequest& request);
	protected:
		SharedData * data;
	};
};


