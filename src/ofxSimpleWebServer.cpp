//
//  ofxSimpleWebServer.cpp
//  SensorData
//
//  Created by Oriol Ferrer Mesià on 30/10/2020.
//
//

#include "ofxSimpleWebServer.h"
#include <Poco/Net/HTTPServerResponse.h>
#include <Poco/Net/HTTPServerRequest.h>

using namespace std;
using namespace Poco::Net;

namespace {

thread_local const std::atomic<int>* currentRequestCounter = nullptr;

struct ActiveRequest{
	explicit ActiveRequest(std::atomic<int>& counter)
	: counter(counter), previousCounter(currentRequestCounter){
		currentRequestCounter = &counter;
		counter.fetch_add(1, std::memory_order_relaxed);
	}

	~ActiveRequest(){
		counter.fetch_sub(1, std::memory_order_relaxed);
		currentRequestCounter = previousCounter;
	}

	std::atomic<int>& counter;
	const std::atomic<int>* previousCounter;
};

} // namespace


ofxSimpleWebServer::ofxSimpleWebServer(){}

ofxSimpleWebServer::~ofxSimpleWebServer() {
	stopServer();
}


void ofxSimpleWebServer::setup(int port, int maxThreads){
	std::lock_guard<std::mutex> lock(lifecycleMutex);

	if(state == State::unconfigured){

		ofLogNotice("ofxSimpleWebServer") << "trying to setup at port " << port;

		//http server params
		HTTPServerParams::Ptr pParams = new HTTPServerParams;
		pParams->setKeepAlive(true);
		pParams->setMaxKeepAliveRequests(2);
		pParams->setKeepAliveTimeout(Poco::Timespan(3, 0));
		pParams->setThreadIdleTime(Poco::Timespan(2,0));
		pParams->setMaxQueued(32);
		pParams->setMaxThreads(maxThreads);

		//customize socket options
		ServerSocket socket(port);
		socket.setLinger(true, 1);
		socket.setNoDelay(true);
		socket.setBlocking(true);
		socket.setReuseAddress(true);

		auto pool = std::make_unique<Poco::ThreadPool>("ofxSimpleWebServerThrPool", 1, MAX(maxThreads, 1), 30);
		HTTPRequestHandlerFactory::Ptr factory = new RequestHandlerFactory(&sharedData);
		auto server = std::make_unique<HTTPServer>(factory, *pool, socket, pParams);
		threadPool = std::move(pool);
		webServer = std::move(server);
		this->port = port;
		this->maxThreads = maxThreads;
		state = State::ready;

		ofLogNotice("ofxSimpleWebServer") << "setup on port " << port;
	}else{
		ofLogError("ofxSimpleWebServer") << "cant setup; already setup!";
	}
}

ofxSimpleWebServer::RequestEvent& ofxSimpleWebServer::getRequestEvent(){
	return sharedData.eventWebRequest;
}

int ofxSimpleWebServer::getNumCurrentRequests(){
	return sharedData.numCurrentRequests.load(std::memory_order_relaxed);
}


string ofxSimpleWebServer::getStats(){
	std::lock_guard<std::mutex> lock(lifecycleMutex);
	if(state == State::unconfigured){
		return {};
	}

	const auto stats = webServer ? readLiveStats() : stoppedStats;
	string msg = "currentThreads:" + ofToString(stats.currentThreads) + "\n";
	msg += "maxThreads:" + ofToString(stats.maxThreads) + "\n";
	msg += "totalConnections:" + ofToString(stats.totalConnections) + "\n";
	msg += "currentConnections:" + ofToString(stats.currentConnections) + "\n";
	msg += "maxConcurrentConnections:" + ofToString(stats.maxConcurrentConnections) + "\n";
	msg += "queuedConnections:" + ofToString(stats.queuedConnections) + "\n";
	msg += "refusedConnections:" + ofToString(stats.refusedConnections) + "\n";
	return msg;
}

ofxSimpleWebServer::Stats ofxSimpleWebServer::readLiveStats() const{
	return {
		webServer->currentThreads(),
		webServer->maxThreads(),
		webServer->totalConnections(),
		webServer->currentConnections(),
		webServer->maxConcurrentConnections(),
		webServer->queuedConnections(),
		webServer->refusedConnections()
	};
}


void ofxSimpleWebServer::startServer(){
	std::unique_lock<std::mutex> lock(lifecycleMutex);
	if(state == State::unconfigured){
		ofLogError("ofxSimpleWebServer") << "can't start server before setup";
		return;
	}
	if(state != State::ready){
		ofLogError("ofxSimpleWebServer") << "can't start server more than once";
		return;
	}

	// Poco changes its running state before starting the accept thread.
	state = State::running;
	try{
		webServer->start();
	}catch(...){
		lock.unlock();
		stopServer();
		throw;
	}
	ofLogNotice("ofxSimpleWebServer") << "starting server!";
}


void ofxSimpleWebServer::stopServer(){
	if(currentRequestCounter == &sharedData.numCurrentRequests){
		ofLogError("ofxSimpleWebServer") << "can't stop server from a request callback";
		return;
	}

	{
		std::unique_lock<std::mutex> lock(lifecycleMutex);
		lifecycleChanged.wait(lock, [this]{ return state != State::stopping; });
		if(state != State::running){
			return;
		}
		state = State::stopping;
	}

	ofLogNotice("ofxSimpleWebServer") << "stopping server!";
	try{
		webServer->stopAll();
		ServerSocket socket(webServer->socket());
		socket.close();
		threadPool->joinAll();

		std::lock_guard<std::mutex> lock(lifecycleMutex);
		stoppedStats = readLiveStats();
		webServer.reset();
		threadPool.reset();
		state = State::stopped;
	}catch(const std::exception& e){
		{
			std::lock_guard<std::mutex> lock(lifecycleMutex);
			state = State::running;
		}
		ofLogError("ofxSimpleWebServer") << "Exception trying to stop server" << e.what();
	}
	lifecycleChanged.notify_all();
}

void ofxSimpleWebServer::RequestEvent::enable(){
	std::lock_guard<std::recursive_mutex> lock(self->mtx);
	Event::enable();
}

void ofxSimpleWebServer::RequestEvent::disable(){
	std::lock_guard<std::recursive_mutex> lock(self->mtx);
	Event::disable();
}

bool ofxSimpleWebServer::RequestEvent::isEnabled() const{
	std::lock_guard<std::recursive_mutex> lock(self->mtx);
	return Event::isEnabled();
}

std::size_t ofxSimpleWebServer::RequestEvent::size() const{
	std::lock_guard<std::recursive_mutex> lock(self->mtx);
	return Event::size();
}

bool ofxSimpleWebServer::RequestEvent::didNotify(){
	std::lock_guard<std::recursive_mutex> lock(self->mtx);
	return Event::didNotify();
}

bool ofxSimpleWebServer::RequestEvent::notify(const void* sender, WebRequestAction& action){
	std::lock_guard<std::recursive_mutex> lock(self->mtx);
	if(!Event::isEnabled()){
		return false;
	}

	// A callback may change the listener list. Iterate a snapshot while other threads wait.
	const auto listeners = self->functions;
	for(const auto& listener : listeners){
		if(listener->notify(sender, action)){
			return true;
		}
	}
	return false;
}


void ofxSimpleWebServer::RequestHandler::handleRequest(Poco::Net::HTTPServerRequest &req, Poco::Net::HTTPServerResponse &resp) {
	const ActiveRequest activeRequest(data->numCurrentRequests);

	if(data->shouldLog){
		ofLogNotice("ofxSimpleWebServer") << "got web request from \"" << req.getHost() << "\" \"" << req.getURI() << "\"";
	}

	try{
		WebRequestAction action = {req, resp, data->server};
		ofNotifyEvent(data->eventWebRequest, action, this);

	}catch(std::exception & e){
		ofLogFatalError("ofxSimpleWebServer") << e.what();
	}
}


//// RequestHandler //////////////////////////////////////////////////////////////////////////////////////////////////////////////

ofxSimpleWebServer::RequestHandler::RequestHandler(SharedData * data){
	this->data = data;
}

//// RequestHandler //////////////////////////////////////////////////////////////////////////////////////////////////////////////

ofxSimpleWebServer::RequestHandlerFactory::RequestHandlerFactory(SharedData * data){
	this->data = data;
}

HTTPRequestHandler* ofxSimpleWebServer::RequestHandlerFactory::createRequestHandler(const HTTPServerRequest& request){
	return new RequestHandler(data);
}
